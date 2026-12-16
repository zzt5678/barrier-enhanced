#include "WorkflowStore.h"

#include "AppConfig.h"

#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QScopedValueRollback>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <QTextBoundaryFinder>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <memory>

namespace {

const int kDefaultMetadataBudgetBytes = 8 * 1024 * 1024;
const int kDefaultPreviewCountLimit = 20;
const int kDefaultPreviewBudgetBytes = 12 * 1024 * 1024;
const int kReceiptLimit = 60;
const int kSuggestionLimit = 40;
const int kBurstSeconds = 15;
const int kSensitivePayloadTtlSeconds = 15 * 60;
const int kSensitivePayloadItemLimitBytes = 256 * 1024;
const int kSensitivePayloadBudgetBytes = 1024 * 1024;
const qint64 kImagePixelLimit = 32 * 1024 * 1024;
const qint64 kImageDecodedByteLimit = 128 * 1024 * 1024;
const qint64 kImageEncodedByteLimit = 32 * 1024 * 1024;
const int kImageDimensionLimit = 16384;

bool admitImage(const QImage& image)
{
    return !image.isNull() && image.width() <= kImageDimensionLimit &&
        image.height() <= kImageDimensionLimit &&
        qint64(image.width()) * image.height() <= kImagePixelLimit &&
        qint64(image.bytesPerLine()) * image.height() <= kImageDecodedByteLimit;
}

// Reject before growing the PNG buffer, including for incompressible images.
class BoundedImageBuffer : public QBuffer {
public:
    explicit BoundedImageBuffer(QByteArray* data) : QBuffer(data) {}
protected:
    qint64 writeData(const char* data, qint64 size) override
    {
        if (size < 0 || pos() > kImageEncodedByteLimit - size ||
            QThread::currentThread()->isInterruptionRequested()) {
            return -1;
        }
        return QBuffer::writeData(data, size);
    }
};

// The digest covers the full representation. Never retain a text prefix as a key.
QString signatureFor(const QByteArray& data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

bool openPrivatePayload(QSaveFile& file)
{
    if (!file.open(QIODevice::WriteOnly)) return false;
#ifndef Q_OS_WIN
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) return false;
#endif
    return true;
}

QString fallbackInboxDir(const QString& storageRoot)
{
    return QDir(storageRoot).filePath(QStringLiteral("inbox"));
}

QString sanitizeInboxDir(const QString& candidate, const QString& storageRoot)
{
    const QString fallback = QDir::cleanPath(fallbackInboxDir(storageRoot));
    QString normalized = QDir::cleanPath(candidate.trimmed());
    if (normalized.isEmpty() || !QDir::isAbsolutePath(normalized)) {
        return fallback;
    }

    const QString native = QDir::fromNativeSeparators(normalized);
    const QStringList parts = native.split('/', QString::SkipEmptyParts);
    for (const QString& part : parts) {
        if (part == QStringLiteral("..")) {
            return fallback;
        }
    }

    return normalized;
}

bool writeImageFile(const QString& filePath, const QImage& image)
{
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QSaveFile file(filePath);
    return openPrivatePayload(file) && image.save(&file, "PNG") && file.commit();
}

void assertWorkflowThread(const QObject* object)
{
    Q_ASSERT(object != nullptr);
    Q_ASSERT(object->thread() == QThread::currentThread());
}

} // namespace

WorkflowStore::WorkflowStore(AppConfig& appConfig, QObject* parent) :
    QObject(parent),
    m_appConfig(&appConfig),
    m_clipboard(nullptr),
    m_interactiveSessionDepth(0),
    m_runtimeMode(WorkflowRuntimeMode::Dormant),
    m_lastActivity(QDateTime::currentDateTimeUtc()),
    m_storageRoot(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)),
    m_ignoreClipboardChanges(false),
    m_sensitivePayloadBytes(0),
    m_nextSensitivePayloadSequence(0)
{
    if (m_storageRoot.isEmpty()) {
        m_storageRoot = appConfig.barrierProgramDir() + QStringLiteral("workflow");
    }

    m_storageRoot = QDir(m_storageRoot).filePath(QStringLiteral("workflow"));
    m_payloadDir = QDir(m_storageRoot).filePath(QStringLiteral("payload"));
    m_previewDir = QDir(m_storageRoot).filePath(QStringLiteral("preview"));
    m_inboxDir = sanitizeInboxDir(appConfig.workflowInboxDir(), m_storageRoot);

    QDir().mkpath(m_storageRoot);
    QDir().mkpath(m_payloadDir);
    QDir().mkpath(m_previewDir);
    if (!QDir().mkpath(m_inboxDir)) {
        m_inboxDir = fallbackInboxDir(m_storageRoot);
        QDir().mkpath(m_inboxDir);
    }

    auto* timer = new QTimer(this);
    timer->setInterval(5000);
    connect(timer, &QTimer::timeout, this, &WorkflowStore::evaluateRuntimeMode);
    connect(&appConfig, &AppConfig::workflowEnabledChanged, this, [this](bool enabled) {
        if (!enabled) {
            ++m_clipboardRevision;
            m_pendingClipboardImage.reset();
            if (m_imageWorker && !m_activeImageIsScreenshot) m_imageWorker->requestInterruption();
            m_lastSignature.clear();
        }
        emit historyEnabledChanged(enabled);
    });
    timer->start();
}

WorkflowStore::~WorkflowStore()
{
    if (m_imageWorker != nullptr) {
        disconnect(m_imageWorker, nullptr, this, nullptr);
        m_imageWorker->requestInterruption();
        m_imageWorker->wait();
        delete m_imageWorker;
    }
    const QStringList contextIds = m_sensitivePayloads.keys();
    for (const QString& contextId : contextIds) {
        eraseSensitivePayload(contextId);
    }
}

void WorkflowStore::attachClipboard(QClipboard* clipboard)
{
    if (m_clipboard == clipboard) {
        return;
    }

    if (m_clipboard != nullptr) {
        disconnect(m_clipboard, &QClipboard::dataChanged, this, &WorkflowStore::handleClipboardChanged);
    }

    m_clipboard = clipboard;
    if (m_clipboard != nullptr) {
        connect(m_clipboard, &QClipboard::dataChanged, this, &WorkflowStore::handleClipboardChanged);
    }
}

void WorkflowStore::setPeerDeviceHint(const QString& peerDevice)
{
    m_peerDeviceHint = peerDevice.trimmed();
}

void WorkflowStore::setInteractiveSessionOpen(bool open)
{
    if (open) {
        ++m_interactiveSessionDepth;
        markActivity(WorkflowRuntimeMode::Active);
        return;
    }

    m_interactiveSessionDepth = qMax(0, m_interactiveSessionDepth - 1);
    evaluateRuntimeMode();
}

QString WorkflowStore::runtimeModeText() const
{
    return workflowRuntimeModeText(m_runtimeMode);
}

bool WorkflowStore::historyEnabled() const
{
    return m_appConfig->getWorkflowEnabled();
}

void WorkflowStore::setHistoryEnabled(bool enabled)
{
    m_appConfig->setWorkflowEnabled(enabled);
    m_appConfig->saveSettings();
}

bool WorkflowStore::copyToClipboard(const QString& contextId, QString* error)
{
    assertWorkflowThread(this);
    auto fail = [error](const QString& message) {
        if (error) *error = message;
        return false;
    };
    const auto* item = contextById(contextId);
    if (!m_clipboard || !item || !item->payloadAvailable)
        return fail(tr("This item is no longer available."));
    const auto bytes = fetchContextPayload(contextId);
    if (bytes.isEmpty()) return fail(tr("This item is no longer available."));

    // Build the complete replacement first. A missing file, decode error or
    // expired secret must leave the current clipboard untouched.
    auto mime = std::make_unique<QMimeData>();
    if (item->kind == ContextKind::Text || item->kind == ContextKind::Link) {
        mime->setText(QString::fromUtf8(bytes.constData(), bytes.size()));
    } else if (item->kind == ContextKind::Image) {
        QBuffer buffer;
        buffer.setData(bytes);
        if (!buffer.open(QIODevice::ReadOnly)) return fail(tr("Cannot read the saved image."));
        QImageReader reader(&buffer, "PNG");
        const auto size = reader.size();
        if (!size.isValid() || size.isEmpty() || size.width() > kImageDimensionLimit ||
            size.height() > kImageDimensionLimit || qint64(size.width()) * size.height() > kImagePixelLimit)
            return fail(tr("Cannot read the saved image."));
        const auto image = reader.read();
        if (!admitImage(image)) return fail(tr("Cannot read the saved image."));
        mime->setImageData(image);
        mime->setData("image/png", bytes);
    } else if (item->kind == ContextKind::File || item->kind == ContextKind::Folder) {
        QList<QUrl> urls;
        const auto paths = QJsonDocument::fromJson(bytes).object().value("paths").toArray();
        if (paths.isEmpty()) return fail(tr("This item is no longer available."));
        for (const auto& path : paths) {
            const QFileInfo file(path.toString());
            if (!file.isAbsolute() || file.isSymLink() || !file.isReadable() ||
                (!file.isFile() && !file.isDir()))
                return fail(tr("A source file is unavailable. The clipboard was not changed."));
            urls.append(QUrl::fromLocalFile(file.absoluteFilePath()));
        }
        mime->setUrls(urls);
#ifdef Q_OS_LINUX
        QByteArray gnome("copy");
        for (const auto& url : urls) gnome += "\n" + url.toEncoded();
        mime->setData("x-special/gnome-copied-files", gnome);
#endif
    } else return fail(tr("This item is no longer available."));
    // A late PNG job must not appear as a newer copy.
    ++m_clipboardRevision;
    m_pendingClipboardImage.reset();
    QScopedValueRollback<bool> restoring(m_ignoreClipboardChanges, true);
    m_clipboard->setMimeData(mime.release(), QClipboard::Clipboard);
    return true;
}

QStringList WorkflowStore::capabilities() const
{
    return {
        QStringLiteral("workflow_v1"),
        QStringLiteral("clipboard_index_v1"),
        QStringLiteral("action_bus_v1"),
        QStringLiteral("suggestions_v1")
    };
}

QString WorkflowStore::payloadPath(const QString& contextId) const
{
    const ContextItem* item = contextById(contextId);
    return item ? item->payloadRef : QString();
}

QString WorkflowStore::previewPath(const QString& contextId) const
{
    const ContextItem* item = contextById(contextId);
    return item ? item->previewRef : QString();
}

QVariantMap WorkflowStore::getContextSummary(const QString& contextId) const
{
    QVariantMap summary;
    const ContextItem* item = contextById(contextId);
    if (item == nullptr) {
        return summary;
    }

    summary.insert(QStringLiteral("id"), item->id);
    summary.insert(QStringLiteral("source_device"), item->sourceDevice);
    summary.insert(QStringLiteral("kind"), contextKindText(item->kind));
    summary.insert(QStringLiteral("summary"), item->summary);
    summary.insert(QStringLiteral("byte_size"), item->byteSize);
    summary.insert(QStringLiteral("preview_ref"), item->previewRef);
    summary.insert(QStringLiteral("sensitivity"), sensitivityText(item->sensitivity));
    summary.insert(QStringLiteral("suggested_actions"), item->suggestedActions);
    summary.insert(QStringLiteral("created_at"), item->createdAt);
    summary.insert(QStringLiteral("expires_at"), item->expiresAt);
    return summary;
}

QByteArray WorkflowStore::fetchContextPayload(const QString& contextId) const
{
    const ContextItem* item = contextById(contextId);
    if (item == nullptr) {
        eraseSensitivePayload(contextId);
        return QByteArray();
    }

    if (item->sensitivity == SensitivityLevel::Sensitive) {
        const QDateTime now = QDateTime::currentDateTimeUtc();
        if (item->expiresAt <= now) {
            eraseSensitivePayload(contextId);
            return QByteArray();
        }

        const auto payload = m_sensitivePayloads.constFind(contextId);
        if (payload == m_sensitivePayloads.constEnd()) {
            return QByteArray();
        }
        if (payload->expiresAt <= now) {
            eraseSensitivePayload(contextId);
            return QByteArray();
        }
        return payload->data;
    }

    if (item->payloadRef.isEmpty()) {
        return QByteArray();
    }

    QFile file(item->payloadRef);
    // A missing, replaced or truncated asset must never be pasted silently.
    const QFileInfo info(file);
    if (item->expiresAt <= QDateTime::currentDateTimeUtc() || info.isSymLink() ||
        !info.isFile() || !file.open(QIODevice::ReadOnly)) return {};
    const auto size = file.size();
    if (size < 0 || size > 32LL * 1024 * 1024 ||
        ((item->kind == ContextKind::Text || item->kind == ContextKind::Link ||
          item->kind == ContextKind::Image) && size != item->byteSize)) return {};
    auto payload = file.read(size + 1);
    if (payload.size() != size || file.error() != QFileDevice::NoError ||
        (item->managedPayload && signatureFor(payload) != item->payloadDigest)) {
        // Let the same original content be captured again after a failed restore.
        if (item == &m_history.constFirst()) m_lastSignature.clear();
        return {};
    }
    return payload;
}

const ContextItem* WorkflowStore::contextById(const QString& contextId) const
{
    for (const ContextItem& item : m_history) {
        if (item.id == contextId) {
            return &item;
        }
    }

    return nullptr;
}

const SuggestionCard* WorkflowStore::suggestionById(const QString& suggestionId) const
{
    for (const SuggestionCard& card : m_suggestions) {
        if (card.id == suggestionId) {
            return &card;
        }
    }

    return nullptr;
}

void WorkflowStore::recordReceipt(const QString& contextId,
                                  const QString& actionId,
                                  const QString& status,
                                  const QString& detail,
                                  bool notify)
{
    assertWorkflowThread(this);

    TransferReceipt receipt;
    receipt.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    receipt.contextId = contextId;
    receipt.actionId = actionId;
    receipt.status = status;
    receipt.detail = detail;
    receipt.createdAt = QDateTime::currentDateTimeUtc();

    m_receipts.prepend(receipt);
    pruneReceipts();
    emit receiptsChanged();
    if (notify) {
        emit notificationRequested(QStringLiteral("Weave Workflow"), detail.isEmpty()
            ? status
            : QStringLiteral("%1: %2").arg(status, detail));
    }
}

void WorkflowStore::recordLogLine(const QString& line)
{
    assertWorkflowThread(this);

    static const QRegularExpression droppedFileExpr(
        QStringLiteral("dropped file \"([^\"]+)\" in \"([^\"]+)\""));
    static const QRegularExpression transferFailedExpr(
        QStringLiteral("drop file failed: (.+)$"));
    static const QRegularExpression remotePreparedExpr(
        QStringLiteral("(?:remote clipboard source prepared|cached local file clipboard for transfer on the active remote screen): session=([^ ]+) items=(\\d+)"));
    static const QRegularExpression remotePrefetchExpr(
        QStringLiteral("remote clipboard prefetch started: direction=([^ ]+) items=(\\d+)(?: target=(.+))?"));
    static const QRegularExpression remoteReceivedExpr(
        QStringLiteral("remote clipboard package received: session=([^ ]+)"));
    static const QRegularExpression remoteMaterializedExpr(
        QStringLiteral("remote clipboard package materialized: session=([^ ]+) items=(\\d+)"));
    static const QRegularExpression remotePublishedExpr(
        QStringLiteral("remote clipboard published locally: session=([^ ]+) items=(\\d+)"));
    static const QRegularExpression remotePublishFailedExpr(
        QStringLiteral("failed to publish remote clipboard locally: session=([^ ]+)"));
    static const QRegularExpression remoteMaterializeFailedExpr(
        QStringLiteral("failed to materialize remote clipboard package: (.+)$"));

    const QRegularExpressionMatch droppedMatch = droppedFileExpr.match(line);
    if (droppedMatch.hasMatch()) {
        const QString fileName = droppedMatch.captured(1);
        const QString directory = droppedMatch.captured(2);
        const QString fullPath = QDir(directory).filePath(fileName);
        ContextItem item = buildPathContext(QStringList{fullPath});
        item.sourceDevice = currentSourceDevice();
        item.summary = QStringLiteral("Received %1").arg(QFileInfo(fullPath).fileName());
        const QString signature = QStringLiteral("drop:%1").arg(fullPath);
        addContextItem(item, signature);
        recordReceipt(item.id,
                      QStringLiteral("save_to_inbox"),
                      QStringLiteral("Saved"),
                      QStringLiteral("Received %1 in %2").arg(fileName, directory));
        return;
    }

    const QRegularExpressionMatch failedMatch = transferFailedExpr.match(line);
    if (failedMatch.hasMatch()) {
        recordReceipt(QString(),
                      QStringLiteral("save_to_inbox"),
                      QStringLiteral("Failed"),
                      failedMatch.captured(1),
                      false);
        return;
    }

    const QRegularExpressionMatch preparedMatch = remotePreparedExpr.match(line);
    if (preparedMatch.hasMatch()) {
        recordReceipt(QString(),
                      QStringLiteral("remote_clipboard"),
                      QStringLiteral("Prepared"),
                      QStringLiteral("Remote clipboard prepared for %1 item(s).").arg(preparedMatch.captured(2)));
        return;
    }

    const QRegularExpressionMatch prefetchMatch = remotePrefetchExpr.match(line);
    if (prefetchMatch.hasMatch()) {
        QString detail = QStringLiteral("Remote clipboard prefetch started for %1 item(s).")
            .arg(prefetchMatch.captured(2));
        if (!prefetchMatch.captured(3).isEmpty()) {
            detail += QStringLiteral(" Target: %1").arg(prefetchMatch.captured(3));
        }
        recordReceipt(QString(),
                      QStringLiteral("remote_clipboard"),
                      QStringLiteral("Prefetching"),
                      detail);
        return;
    }

    const QRegularExpressionMatch receivedMatch = remoteReceivedExpr.match(line);
    if (receivedMatch.hasMatch()) {
        recordReceipt(QString(),
                      QStringLiteral("remote_clipboard"),
                      QStringLiteral("Received"),
                      QStringLiteral("Remote clipboard package received."));
        return;
    }

    const QRegularExpressionMatch materializedMatch = remoteMaterializedExpr.match(line);
    if (materializedMatch.hasMatch()) {
        recordReceipt(QString(),
                      QStringLiteral("remote_clipboard"),
                      QStringLiteral("Materialized"),
                      QStringLiteral("Remote files materialized (%1 item(s)); clipboard publication is pending.")
                          .arg(materializedMatch.captured(2)));
        return;
    }

    const QRegularExpressionMatch publishedMatch = remotePublishedExpr.match(line);
    if (publishedMatch.hasMatch()) {
        recordReceipt(QString(),
                      QStringLiteral("remote_clipboard"),
                      QStringLiteral("Ready"),
                      QStringLiteral("Remote clipboard published locally with %1 item(s).").arg(publishedMatch.captured(2)));
        return;
    }

    const QRegularExpressionMatch publishFailedMatch = remotePublishFailedExpr.match(line);
    if (publishFailedMatch.hasMatch()) {
        recordReceipt(QString(),
                      QStringLiteral("remote_clipboard"),
                      QStringLiteral("Failed"),
                      QStringLiteral("Remote clipboard could not be published locally."),
                      false);
        return;
    }

    const QRegularExpressionMatch materializeFailedMatch = remoteMaterializeFailedExpr.match(line);
    if (materializeFailedMatch.hasMatch()) {
        recordReceipt(QString(),
                      QStringLiteral("remote_clipboard"),
                      QStringLiteral("Failed"),
                      materializeFailedMatch.captured(1),
                      false);
        return;
    }

    if (line.contains(QStringLiteral("file transfer finished"))) {
        recordReceipt(QString(),
                      QStringLiteral("save_to_inbox"),
                      QStringLiteral("Reported"),
                      QStringLiteral("Core reported a finished transfer; destination publication is not verified by this log."));
    }
}

bool WorkflowStore::addCapturedImageContext(const QImage& image, QString* contextId)
{
    assertWorkflowThread(this);

    if (contextId != nullptr) {
        contextId->clear();
    }
    if (!admitImage(image)) {
        return false;
    }

    ContextItem item = buildImageContext(image);
    if (!item.payloadAvailable) {
        return false;
    }
    item.summary = QStringLiteral("Screenshot %1x%2").arg(image.width()).arg(image.height());
    item.sourceDevice = m_appConfig->screenName();
    const QString signature = QStringLiteral("screenshot:%1:%2:%3")
        .arg(item.summary)
        .arg(item.createdAt.toSecsSinceEpoch())
        .arg(item.byteSize);
    addContextItem(item, signature);
    recordReceipt(item.id,
                  QStringLiteral("capture_screenshot"),
                  QStringLiteral("Captured"),
                  QStringLiteral("Saved a screenshot to the workflow history."));

    if (contextId != nullptr) {
        *contextId = item.id;
    }

    return true;
}

bool WorkflowStore::queueImageContext(const QImage& image, bool screenshot, QString* requestId)
{
    assertWorkflowThread(this);
    if (requestId != nullptr) { requestId->clear(); }
    if (m_imageWorker != nullptr || !admitImage(image)) { return false; }
    m_activeImageBytes = qint64(image.bytesPerLine()) * image.height();
    m_activeImageIsScreenshot = screenshot;
    struct Result {
        ContextItem item;
        QString signature;
        bool adopted = false;
        ~Result() {
            // A shutdown may discard the queued GUI completion callback.
            if (!adopted) {
                if (!item.payloadRef.isEmpty()) { QFile::remove(item.payloadRef); }
                if (!item.previewRef.isEmpty()) { QFile::remove(item.previewRef); }
            }
        }
    };
    auto result = std::make_shared<Result>();
    auto& item = result->item;
    item.id = newContextId();
    item.sourceDevice = screenshot ? m_appConfig->screenName() : currentSourceDevice();
    item.kind = ContextKind::Image;
    item.summary = QStringLiteral("%1 %2x%3")
        .arg(screenshot ? QStringLiteral("Screenshot") : QStringLiteral("Image"))
        .arg(image.width()).arg(image.height());
    item.mimeType = QStringLiteral("image/png");
    item.createdAt = QDateTime::currentDateTimeUtc();
    item.expiresAt = item.createdAt.addDays(7);
    const QString payload = storageFilePath("payload", item.id, ".png");
    const QString preview = storageFilePath("preview", item.id, ".png");
    const quint64 revision = m_clipboardRevision;
    if (requestId != nullptr) { *requestId = item.id; }
    m_imageWorker = QThread::create([image, payload, preview, result]() {
        // QImage is implicitly shared; no eager second decoded snapshot.
        try {
            QByteArray data;
            BoundedImageBuffer buffer(&data);
            if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG") || data.isEmpty()) { return; }
            QSaveFile file(payload);
            if (!openPrivatePayload(file) || file.write(data) != data.size() ||
                QThread::currentThread()->isInterruptionRequested() || !file.commit()) { return; }
            result->item.payloadRef = payload;
            result->item.managedPayload = true;
            result->item.byteSize = data.size();
            result->item.payloadDigest = signatureFor(data);
            result->signature = QStringLiteral("image:") + result->item.payloadDigest;
            if (!QThread::currentThread()->isInterruptionRequested() &&
                writeImageFile(preview, image.scaled(320, 240, Qt::KeepAspectRatio, Qt::SmoothTransformation))) {
                result->item.previewRef = preview;
                result->item.managedPreview = true;
            }
            result->item.payloadAvailable = !QThread::currentThread()->isInterruptionRequested();
        }
        catch (const std::exception&) { result->item.payloadAvailable = false; }
        if (!result->item.payloadAvailable) {
            QFile::remove(payload);
            QFile::remove(preview);
        }
    });
    connect(m_imageWorker, &QThread::finished, this, [this, result, screenshot, revision]() {
        m_imageWorker->deleteLater();
        m_imageWorker = nullptr;
        m_activeImageBytes = 0;
        const bool current = screenshot || revision == m_clipboardRevision;
        const bool success = result->item.payloadAvailable && current;
        if (success) {
            addContextItem(result->item, screenshot ? "screenshot:" + result->item.id : result->signature);
            result->adopted = true;
        }
        else { removeManagedAssets(result->item); }
        if (screenshot) {
            recordReceipt(result->item.id, "capture_screenshot", success ? "Captured" : "Failed",
                          success ? "Saved screenshot to workflow history." : "Screenshot encoding or storage failed.");
        }
        // At most one latest pending snapshot, sharing the decoded byte budget
        // with the active image. A text update clears this slot.
        auto pending = std::move(m_pendingClipboardImage);
        if (pending) { queueImageContext(*pending, false); }
        emit imageContextFinished(result->item.id, success);
    });
    if (screenshot) { recordReceipt(item.id, "capture_screenshot", "Queued", "Encoding screenshot…", false); }
    m_imageWorker->start();
    return true;
}

void WorkflowStore::handleClipboardChanged()
{
    assertWorkflowThread(this);

    if (!m_appConfig->getWorkflowEnabled() || m_ignoreClipboardChanges || m_clipboard == nullptr) {
        return;
    }
    // A new change is activity for explicitly enabled history. Never read on
    // startup or on a timer, and never capture while history is disabled.
    consumeClipboardMime(m_clipboard->mimeData());
}

void WorkflowStore::evaluateRuntimeMode()
{
    assertWorkflowThread(this);

    const QDateTime now = QDateTime::currentDateTimeUtc();
    const int previousHistorySize = m_history.size();
    const int previousSuggestionSize = m_suggestions.size();
    pruneHistory();
    pruneSuggestions();
    if (m_history.size() != previousHistorySize) {
        emit historyChanged();
    }
    if (m_suggestions.size() != previousSuggestionSize) {
        emit suggestionsChanged();
    }

    const qint64 idleSeconds = m_lastActivity.secsTo(now);

    if (now < m_burstUntil) {
        setRuntimeModeInternal(WorkflowRuntimeMode::Burst);
        return;
    }

    if (m_interactiveSessionDepth == 0 &&
        idleSeconds >= qMax(10, m_appConfig->getWorkflowDormantSeconds())) {
        prunePreviewAssets();
        setRuntimeModeInternal(WorkflowRuntimeMode::Dormant);
        return;
    }

    setRuntimeModeInternal(WorkflowRuntimeMode::Active);
}

ContextItem WorkflowStore::buildTextContext(const QString& text, const QByteArray& bytes,
                                           const QString& digest)
{
    ContextItem item;
    item.id = newContextId();
    item.sourceDevice = currentSourceDevice();
    item.kind = looksLikeUrl(text) ? ContextKind::Link : ContextKind::Text;
    item.byteSize = bytes.size();
    item.mimeType = item.kind == ContextKind::Link
        ? QStringLiteral("text/uri-list")
        : QStringLiteral("text/plain");
    item.sensitivity = detectSensitivity(text);
    item.summary = item.sensitivity == SensitivityLevel::Sensitive
        ? QStringLiteral("Sensitive text (%1 bytes)").arg(item.byteSize)
        : summarizeText(text);
    item.createdAt = QDateTime::currentDateTimeUtc();
    if (item.sensitivity == SensitivityLevel::Sensitive) {
        item.expiresAt = item.createdAt.addSecs(kSensitivePayloadTtlSeconds);
        item.payloadAvailable = storeSensitivePayload(item.id, bytes, item.expiresAt);
    }
    else {
        item.expiresAt = item.createdAt.addDays(7);
        item.payloadDigest = digest;
        item.payloadRef = writeBinaryPayload(
            item.id,
            bytes,
            item.kind == ContextKind::Link ? QStringLiteral(".url.txt") : QStringLiteral(".txt"));
        item.payloadAvailable = !item.payloadRef.isEmpty();
        item.managedPayload = item.payloadAvailable;
    }
    return item;
}

ContextItem WorkflowStore::buildImageContext(const QImage& image)
{
    ContextItem item;
    if (!admitImage(image)) {
        return item;
    }
    item.id = newContextId();
    item.sourceDevice = currentSourceDevice();
    item.kind = ContextKind::Image;
    item.summary = QStringLiteral("Image %1x%2").arg(image.width()).arg(image.height());
    item.mimeType = QStringLiteral("image/png");
    item.sensitivity = SensitivityLevel::Normal;
    item.createdAt = QDateTime::currentDateTimeUtc();
    item.expiresAt = item.createdAt.addDays(7);

    QByteArray data;
    BoundedImageBuffer buffer(&data);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG") || data.isEmpty()) {
        return item;
    }
    item.byteSize = data.size();
    item.payloadDigest = signatureFor(data);
    item.payloadRef = writeBinaryPayload(item.id, data, QStringLiteral(".png"));
    if (item.payloadRef.isEmpty()) {
        return item;
    }
    item.previewRef = writePreviewImage(item.id, image);
    item.payloadAvailable = !item.payloadRef.isEmpty();
    item.managedPayload = item.payloadAvailable;
    item.managedPreview = !item.previewRef.isEmpty();
    return item;
}

ContextItem WorkflowStore::buildUrlsContext(const QList<QUrl>& urls)
{
    QStringList localPaths;
    QStringList remoteUrls;
    bool hasFolders = false;
    qint64 byteSize = 0;

    if (urls.size() > 1024) return {};
    for (const QUrl& url : urls) {
        if (!url.isValid() || url.isEmpty()) return {};
        if (!url.isLocalFile()) {
            remoteUrls << url.toString();
            continue;
        }
        if (!url.host().isEmpty() && url.host().compare("localhost", Qt::CaseInsensitive)) return {};
        QUrl localUrl(url);
        localUrl.setHost(QString());
        const QString localPath = localUrl.toLocalFile();
        QFileInfo info(localPath);
        if (!info.isAbsolute() || info.isSymLink() || !info.exists() || (!info.isFile() && !info.isDir())) return {};

        localPaths << info.absoluteFilePath();
        if (info.isDir()) {
            hasFolders = true;
        }
        else {
            byteSize += info.size();
        }
    }

    if (!localPaths.isEmpty() && !remoteUrls.isEmpty()) return {};
    if (localPaths.isEmpty()) {
        if (remoteUrls.isEmpty()) return {};
        const auto text = remoteUrls.join(QLatin1Char('\n'));
        const auto bytes = text.toUtf8();
        return buildTextContext(text, bytes, signatureFor(bytes));
    }

    return buildPathContext(localPaths, hasFolders, byteSize);
}

ContextItem WorkflowStore::buildPathContext(const QStringList& paths)
{
    bool hasFolders = false;
    qint64 byteSize = 0;
    for (const QString& path : paths) {
        QFileInfo info(path);
        if (info.isDir()) {
            hasFolders = true;
            continue;
        }
        if (info.isFile()) {
            byteSize += info.size();
        }
    }
    return buildPathContext(paths, hasFolders, byteSize);
}

ContextItem WorkflowStore::buildPathContext(const QStringList& paths, bool hasFolders, qint64 knownBytes)
{
    ContextItem item;
    item.id = newContextId();
    item.sourceDevice = currentSourceDevice();
    item.kind = hasFolders ? ContextKind::Folder : ContextKind::File;
    item.summary = summarizePaths(paths, hasFolders);
    item.pathCount = paths.size();
    if (!paths.isEmpty()) item.firstFileName = QFileInfo(paths.front()).fileName();
    item.byteSize = knownBytes;
    item.mimeType = QStringLiteral("application/x-weave-path-manifest");
    item.sensitivity = SensitivityLevel::Normal;
    item.createdAt = QDateTime::currentDateTimeUtc();
    item.expiresAt = item.createdAt.addDays(14);
    item.payloadRef = writeJsonPayload(item, paths);
    item.payloadAvailable = !item.payloadRef.isEmpty();
    item.managedPayload = item.payloadAvailable;
    return item;
}

void WorkflowStore::consumeClipboardMime(const QMimeData* mimeData)
{
    if (mimeData == nullptr) {
        return;
    }
    ++m_clipboardRevision;
    m_pendingClipboardImage.reset();
    if (m_imageWorker != nullptr && !m_activeImageIsScreenshot) {
        m_imageWorker->requestInterruption();
    }

    ContextItem item;
    QString signature;

    // Respect clipboard providers that explicitly mark data as private. A
    // non-history copy must still supersede an earlier in-flight image.
    for (const auto& type : mimeData->formats()) {
        if (type.contains("org.nspasteboard.ConcealedType",Qt::CaseInsensitive) ||
            type.contains("org.nspasteboard.TransientType",Qt::CaseInsensitive) ||
            (type == "application/x-kde-passwordManagerHint" && mimeData->data(type) == "secret"))
            return;
    }
    const auto urls = mimeData->hasUrls() ? mimeData->urls() : QList<QUrl>();
    if (!urls.isEmpty()) {
        item = buildUrlsContext(urls);
        if (item.id.isEmpty()) {
            recordReceipt({}, "clipboard_files", "Skipped",
                          "Cannot use every file in this selection. Copy the original files again.", false);
            return;
        }
        // Preserve ordering and boundaries, even for names containing delimiters.
        QJsonArray entries;
        for (const QUrl& url : urls) entries.append(url.toString(QUrl::FullyEncoded));
        signature = "urls:" + signatureFor(QJsonDocument(entries).toJson(QJsonDocument::Compact));
    }
    else if (mimeData->hasImage()) {
        const QImage image = qvariant_cast<QImage>(mimeData->imageData());
        if (image.isNull()) {
            return;
        }
        if (!admitImage(image)) {
            recordReceipt(QString(), "clipboard_image", "Skipped",
                          "Clipboard image exceeds the image dimensions or decoded byte budget.", false);
            return;
        }
        if (m_imageWorker != nullptr) {
            const qint64 bytes = qint64(image.bytesPerLine()) * image.height();
            if (bytes <= kImageDecodedByteLimit - m_activeImageBytes) {
                m_pendingClipboardImage = std::make_unique<QImage>(image);
                if (!m_activeImageIsScreenshot) { m_imageWorker->requestInterruption(); }
            }
            else {
                recordReceipt(QString(), "clipboard_image", "Skipped",
                              "Latest clipboard image exceeds the active/pending image budget.", false);
            }
        }
        else { queueImageContext(image, false); }
        return;
    }
    else if (mimeData->hasText()) {
        // Plain text can be a command, quoted path or indented source code.
        // Only an actual URL/file selection has file semantics.
        const QString text = mimeData->text();
        if (text.isEmpty()) return;
        const QByteArray bytes = text.toUtf8();
        if (bytes.size() > 32 * 1024 * 1024) {
            recordReceipt({}, "clipboard_text", "Skipped", "Text is too large for local history.", false);
            return;
        }
        const bool sensitive = detectSensitivity(text) == SensitivityLevel::Sensitive;
        const auto digest = signatureFor(bytes);
        signature = (sensitive ? "sensitive:" : "text:") + digest;
        if (isCurrentDuplicate(signature)) return;
        item = buildTextContext(text, bytes, digest);
    }
    else {
        return;
    }

    if (item.sensitivity == SensitivityLevel::Sensitive &&
        !signature.startsWith(QStringLiteral("sensitive:"))) {
        const QByteArray fingerprint = QCryptographicHash::hash(
            signature.toUtf8(), QCryptographicHash::Sha256).toHex();
        signature = QStringLiteral("sensitive:%1:%2")
            .arg(contextKindText(item.kind), QString::fromLatin1(fingerprint));
    }

    addContextItem(item, signature);
}

bool WorkflowStore::isCurrentDuplicate(const QString& signature) const
{
    if (m_history.isEmpty() || m_lastSignature != signature) return false;
    const auto& item = m_history.first();
    if (!item.payloadAvailable || item.expiresAt <= QDateTime::currentDateTimeUtc()) return false;
    if (item.sensitivity == SensitivityLevel::Sensitive) return m_sensitivePayloads.contains(item.id);
    const QFileInfo file(item.payloadRef);
    return file.isFile() && !file.isSymLink() &&
        (item.kind == ContextKind::File || item.kind == ContextKind::Folder || file.size() == item.byteSize);
}

void WorkflowStore::addContextItem(ContextItem item, const QString& signature)
{
    if (isCurrentDuplicate(signature)) {
        removeManagedAssets(item);
        return;
    }

    m_lastSignature = signature;
    item.suggestedActions.clear();

    m_history.prepend(item);
    addSuggestionsForItem(m_history.front());
    pruneHistory();
    pruneSuggestions();
    markActivity(item.byteSize > (1024 * 1024) ? WorkflowRuntimeMode::Burst : WorkflowRuntimeMode::Active);
    emit historyChanged();
}

void WorkflowStore::addSuggestionsForItem(const ContextItem& item)
{
    if (!m_appConfig->getSuggestionsEnabled() ||
        item.sensitivity == SensitivityLevel::Sensitive) {
        return;
    }

    const auto addSuggestion = [&](const QString& actionId,
                                   double confidence,
                                   bool requiresConfirmation = false)
    {
        SuggestionCard card;
        card.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        card.contextId = item.id;
        card.source = item.sourceDevice;
        card.targetDevice = QStringLiteral("local");
        card.actionId = actionId;
        card.previewText = item.summary;
        card.confidence = confidence;
        card.expiresAt = QDateTime::currentDateTimeUtc().addSecs(3600);
        card.requiresConfirmation = requiresConfirmation || item.sensitivity == SensitivityLevel::Sensitive;
        m_suggestions.prepend(card);
    };

    switch (item.kind) {
    case ContextKind::Link:
        addSuggestion(QStringLiteral("open_link"), 0.98, item.sensitivity == SensitivityLevel::Sensitive);
        addSuggestion(QStringLiteral("save_to_inbox"), 0.84);
        break;
    case ContextKind::Image:
        addSuggestion(QStringLiteral("open_file"), 0.86);
        addSuggestion(QStringLiteral("save_to_inbox"), 0.90);
        break;
    case ContextKind::File:
    case ContextKind::Folder:
        addSuggestion(QStringLiteral("open_file"), 0.88);
        addSuggestion(QStringLiteral("reveal_in_folder"), 0.93);
        addSuggestion(QStringLiteral("save_to_inbox"), 0.72);
        break;
    case ContextKind::Text:
        addSuggestion(QStringLiteral("save_to_inbox"), 0.78, item.sensitivity == SensitivityLevel::Sensitive);
        break;
    case ContextKind::Unknown:
    default:
        addSuggestion(QStringLiteral("save_to_inbox"), 0.55);
        break;
    }

    for (const SuggestionCard& card : m_suggestions) {
        if (card.contextId == item.id) {
            if (!m_history.isEmpty()) {
                m_history.front().suggestedActions << card.actionId;
            }
        }
    }

    emit suggestionsChanged();
}

void WorkflowStore::pruneHistory()
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    bool removedLatest = false;
    for (int i = m_history.size() - 1; i >= 0; --i) {
        if (m_history.at(i).expiresAt <= now) {
            removedLatest = removedLatest || i == 0;
            removeManagedAssets(m_history.at(i));
            m_history.removeAt(i);
        }
    }

    const int historyLimit = qMax(10, m_appConfig->getWorkflowHistoryLimit());

    while (m_history.size() > historyLimit || totalHistoryBytes() > kDefaultMetadataBudgetBytes) {
        removeManagedAssets(m_history.back());
        m_history.removeLast();
    }

    if (removedLatest) {
        m_lastSignature.clear();
    }
}

void WorkflowStore::pruneSuggestions()
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    for (int i = m_suggestions.size() - 1; i >= 0; --i) {
        if (m_suggestions.at(i).expiresAt < now || contextById(m_suggestions.at(i).contextId) == nullptr) {
            m_suggestions.removeAt(i);
        }
    }

    while (m_suggestions.size() > kSuggestionLimit) {
        m_suggestions.removeLast();
    }
}

void WorkflowStore::pruneReceipts()
{
    while (m_receipts.size() > kReceiptLimit) {
        m_receipts.removeLast();
    }
}

void WorkflowStore::prunePreviewAssets()
{
    while (totalPreviewBytes() > kDefaultPreviewBudgetBytes) {
        bool removedPreview = false;
        for (int i = m_history.size() - 1; i >= 0; --i) {
            ContextItem& item = m_history[i];
            if (!item.previewRef.isEmpty() && item.managedPreview) {
                QFile::remove(item.previewRef);
                item.previewRef.clear();
                item.managedPreview = false;
                removedPreview = true;
                break;
            }
        }

        if (!removedPreview) {
            break;
        }
    }

    int previewCount = 0;
    for (int i = 0; i < m_history.size(); ++i) {
        ContextItem& item = m_history[i];
        if (item.previewRef.isEmpty()) {
            continue;
        }

        ++previewCount;
        if (previewCount > kDefaultPreviewCountLimit && item.managedPreview) {
            QFile::remove(item.previewRef);
            item.previewRef.clear();
            item.managedPreview = false;
        }
    }
}

void WorkflowStore::removeManagedAssets(const ContextItem& item)
{
    eraseSensitivePayload(item.id);

    if (item.managedPayload && !item.payloadRef.isEmpty()) {
        QFile::remove(item.payloadRef);
    }

    if (item.managedPreview && !item.previewRef.isEmpty()) {
        QFile::remove(item.previewRef);
    }
}

void WorkflowStore::markActivity(WorkflowRuntimeMode preferredMode)
{
    m_lastActivity = QDateTime::currentDateTimeUtc();
    if (preferredMode == WorkflowRuntimeMode::Burst) {
        m_burstUntil = m_lastActivity.addSecs(kBurstSeconds);
    }
    setRuntimeModeInternal(preferredMode);
}

void WorkflowStore::setRuntimeModeInternal(WorkflowRuntimeMode mode)
{
    if (m_runtimeMode == mode) {
        return;
    }

    m_runtimeMode = mode;
    emit runtimeModeChanged(workflowRuntimeModeText(mode));
}

QString WorkflowStore::newContextId() const
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString WorkflowStore::currentSourceDevice() const
{
    // The local pasteboard alone does not identify the original sender.
    return m_appConfig->screenName();
}

QString WorkflowStore::storageFilePath(const QString& subDir, const QString& id, const QString& suffix) const
{
    const QString directory = QDir(m_storageRoot).filePath(subDir);
    QDir().mkpath(directory);
    return QDir(directory).filePath(id + suffix);
}

QString WorkflowStore::writeBinaryPayload(const QString& id, const QByteArray& data, const QString& suffix)
{
    const QString filePath = storageFilePath(QStringLiteral("payload"), id, suffix);
    QSaveFile file(filePath);
    if (!openPrivatePayload(file)) {
        return QString();
    }

    return file.write(data) == data.size() && file.commit() ? filePath : QString();
}

QString WorkflowStore::writeJsonPayload(ContextItem& item, const QStringList& paths)
{
    QJsonObject root;
    QJsonArray items;
    for (const QString& path : paths) {
        items.append(path);
    }

    root.insert(QStringLiteral("paths"), items);
    root.insert(QStringLiteral("createdAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));

    const auto bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
    item.payloadDigest = signatureFor(bytes);
    return writeBinaryPayload(item.id, bytes, QStringLiteral(".json"));
}

QString WorkflowStore::writePreviewImage(const QString& id, const QImage& image)
{
    const QString filePath = storageFilePath(QStringLiteral("preview"), id, QStringLiteral(".png"));
    const QImage preview = image.scaled(320, 240, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return writeImageFile(filePath, preview) ? filePath : QString();
}

QString WorkflowStore::summarizeText(const QString& text) const
{
    QString summary = text.left(1024).simplified();
    if (summary.isEmpty()) return tr("Whitespace");
    if (summary.size() > 320) {
        QTextBoundaryFinder boundary(QTextBoundaryFinder::Grapheme, summary);
        boundary.setPosition(318);
        summary = summary.left(qMax(0, boundary.toPreviousBoundary())) + QStringLiteral("...");
    }
    return summary;
}

QString WorkflowStore::summarizePaths(const QStringList& paths, bool hasFolders) const
{
    if (paths.isEmpty()) {
        return hasFolders ? QStringLiteral("Folder reference") : QStringLiteral("File reference");
    }

    QFileInfo first(paths.first());
    if (paths.size() == 1) {
        return first.fileName().isEmpty() ? first.absoluteFilePath() : first.fileName();
    }

    return QStringLiteral("%1 and %2 more item(s)")
        .arg(first.fileName().isEmpty() ? first.absoluteFilePath() : first.fileName())
        .arg(paths.size() - 1);
}

qint64 WorkflowStore::approximateMetadataBytes(const ContextItem& item) const
{
    return (item.summary.size() + item.sourceDevice.size() + item.previewRef.size() +
            item.payloadRef.size() + item.mimeType.size()) * 2 + 512;
}

qint64 WorkflowStore::totalHistoryBytes() const
{
    qint64 total = 0;
    for (const ContextItem& item : m_history) {
        total += approximateMetadataBytes(item);
    }
    return total;
}

qint64 WorkflowStore::totalPreviewBytes() const
{
    qint64 total = 0;
    for (const ContextItem& item : m_history) {
        if (!item.previewRef.isEmpty()) {
            total += QFileInfo(item.previewRef).size();
        }
    }
    return total;
}

SensitivityLevel WorkflowStore::detectSensitivity(const QString& text) const
{
    static const QList<QRegularExpression> patterns = {
        QRegularExpression(QStringLiteral("(?i)(api[_-]?key|token|secret|password)\\s*[:=]\\s*\\S+")),
        QRegularExpression(QStringLiteral("(?<!\\d)\\d{6}(?!\\d)")),
        QRegularExpression(QStringLiteral("(?i)-----BEGIN [A-Z ]+PRIVATE KEY-----")),
        QRegularExpression(QStringLiteral("(?i)gh[pousr]_[A-Za-z0-9_]{20,}")),
        QRegularExpression(QStringLiteral("(?i)sk-[A-Za-z0-9]{20,}"))
    };

    for (const QRegularExpression& pattern : patterns) {
        if (pattern.match(text).hasMatch()) {
            return SensitivityLevel::Sensitive;
        }
    }

    return SensitivityLevel::Normal;
}

bool WorkflowStore::looksLikeUrl(const QString& text) const
{
    if (text.size() > 8192 || text.contains('\n') || text.contains('\r') ||
        text != text.trimmed()) return false;
    const QUrl url(text, QUrl::StrictMode);
    return url.isValid() && !url.host().isEmpty() &&
        (url.scheme() == "http" || url.scheme() == "https");
}

bool WorkflowStore::storeSensitivePayload(const QString& contextId,
                                          const QByteArray& payload,
                                          const QDateTime& expiresAt)
{
    pruneSensitivePayloads(QDateTime::currentDateTimeUtc());
    eraseSensitivePayload(contextId);

    if (payload.isEmpty() || payload.size() > kSensitivePayloadItemLimitBytes) {
        return false;
    }

    while (!m_sensitivePayloads.isEmpty() &&
           m_sensitivePayloadBytes + payload.size() > kSensitivePayloadBudgetBytes) {
        auto oldest = m_sensitivePayloads.constBegin();
        for (auto it = m_sensitivePayloads.constBegin(); it != m_sensitivePayloads.constEnd(); ++it) {
            if (it->sequence < oldest->sequence) {
                oldest = it;
            }
        }
        const QString evictedId = oldest.key();
        for (ContextItem& item : m_history) {
            if (item.id == evictedId) {
                item.payloadAvailable = false;
                break;
            }
        }
        eraseSensitivePayload(evictedId);
    }

    SensitivePayload entry;
    entry.data = payload;
    entry.expiresAt = expiresAt;
    entry.sequence = ++m_nextSensitivePayloadSequence;
    m_sensitivePayloads.insert(contextId, entry);
    m_sensitivePayloadBytes += payload.size();
    return true;
}

void WorkflowStore::eraseSensitivePayload(const QString& contextId) const
{
    auto entry = m_sensitivePayloads.find(contextId);
    if (entry == m_sensitivePayloads.end()) {
        return;
    }

    m_sensitivePayloadBytes -= entry->data.size();
    entry->data.fill('\0');
    m_sensitivePayloads.erase(entry);
}

void WorkflowStore::pruneSensitivePayloads(const QDateTime& now) const
{
    QStringList expired;
    for (auto it = m_sensitivePayloads.constBegin(); it != m_sensitivePayloads.constEnd(); ++it) {
        if (it->expiresAt <= now) {
            expired.append(it.key());
        }
    }

    for (const QString& contextId : expired) {
        eraseSensitivePayload(contextId);
    }
}

#if defined(BARRIER_TEST_ENV)
QString WorkflowStore::testAddTextContext(const QString& text)
{
    const QString previousId = m_history.isEmpty() ? QString() : m_history.front().id;
    QMimeData mimeData;
    mimeData.setText(text);
    consumeClipboardMime(&mimeData);
    if (m_history.isEmpty() || m_history.front().id == previousId) {
        return QString();
    }
    return m_history.front().id;
}

void WorkflowStore::testExpireContext(const QString& contextId)
{
    for (ContextItem& item : m_history) {
        if (item.id == contextId) {
            item.expiresAt = QDateTime::currentDateTimeUtc().addSecs(-1);
            return;
        }
    }
}

void WorkflowStore::testRemoveContext(const QString& contextId)
{
    for (int i = 0; i < m_history.size(); ++i) {
        if (m_history.at(i).id == contextId) {
            removeManagedAssets(m_history.at(i));
            m_history.removeAt(i);
            return;
        }
    }
}
#endif
