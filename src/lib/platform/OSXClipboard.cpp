/*
 * barrier -- mouse and keyboard sharing utility
 * Copyright (C) 2012-2016 Symless Ltd.
 * Copyright (C) 2004 Chris Schoeneman
 *
 * This package is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * found in the file LICENSE that should have accompanied this file.
 *
 * This package is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "platform/OSXClipboard.h"

#include "barrier/Clipboard.h"
#include "barrier/RemoteFileClipboard.h"
#include "platform/OSXClipboardUTF16Converter.h"
#include "platform/OSXClipboardTextConverter.h"
#include "platform/OSXClipboardBMPConverter.h"
#include "platform/OSXClipboardPNGConverter.h"
#include "platform/OSXClipboardHTMLConverter.h"
#include "base/Log.h"
#include "base/Unicode.h"
#include "arch/XArch.h"

#include <climits>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <chrono>

namespace {

// Prefer the native UTF-8 flavor. The wire representation is already UTF-8,
// so multilingual text does not need a conversion through the system encoding.
class NativeUtf8Text final : public OSXClipboardAnyTextConverter {
public:
    CFStringRef getOSXFormat() const override { return CFSTR("public.utf8-plain-text"); }
protected:
    std::string doFromIClipboard(const std::string& data) const override {
        return Unicode::isUTF8(data) ? data : std::string();
    }
    std::string doToIClipboard(const std::string& data) const override {
        return Unicode::isUTF8(data) ? data : std::string();
    }
};

// Pasteboard.h explicitly marks Carbon Pasteboard APIs not thread safe.
// All instances, including private staging boards, serialize their native
// access. OSXScreen never acquires this mutex: it only queues worker jobs.
std::recursive_mutex pasteboardMutex;

struct CFDataDeleter {
    void operator()(const __CFData* value) const { CFRelease(value); }
};
using OwnedCFData = std::unique_ptr<const __CFData, CFDataDeleter>;

using ClipboardClock = std::chrono::steady_clock;
double elapsedMilliseconds(ClipboardClock::time_point began)
{
    return std::chrono::duration<double, std::milli>(ClipboardClock::now() - began).count();
}

CFStringRef kFileUrlFlavor()
{
    return CFSTR("public.file-url");
}

std::string utf8FromCFString(CFStringRef value)
{
    if (value == NULL) {
        return std::string();
    }

    const CFIndex length = CFStringGetLength(value);
    const CFIndex size = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    std::string output(static_cast<size_t>(size), '\0');
    if (!CFStringGetCString(value, &output[0], size, kCFStringEncodingUTF8)) {
        return std::string();
    }
    output.resize(strlen(output.c_str()));
    return output;
}

// Checking availability must not ask a promised-data provider to render
// every file URL twice. Only get() reads the actual URLs.
bool hasFileUrls(PasteboardRef pboard)
{
    ItemCount count = 0;
    if (PasteboardGetItemCount(pboard, &count) != noErr) return false;
    for (ItemCount i = 1; i <= count; ++i) {
        PasteboardItemID item;
        PasteboardFlavorFlags flags;
        if (PasteboardGetItemIdentifier(pboard, i, &item) == noErr &&
            PasteboardGetItemFlavorFlags(pboard, item, kFileUrlFlavor(), &flags) == noErr)
            return true;
    }
    return false;
}

std::vector<barrier::fs::path> readFileUrls(PasteboardRef pboard)
{
    std::vector<barrier::fs::path> paths;
    ItemCount count = 0;
    if (PasteboardGetItemCount(pboard, &count) != noErr) return {};
    std::size_t bytes = 0;
    for (ItemCount i = 1; i <= count; ++i) {
        PasteboardItemID item;
        if (PasteboardGetItemIdentifier(pboard, i, &item) != noErr) return {};
        PasteboardFlavorFlags flags;
        if (PasteboardGetItemFlavorFlags(pboard, item, kFileUrlFlavor(), &flags) != noErr)
            continue; // A separate text/preview item is not a file.
        if (paths.size() >= RemoteFileClipboard::kMaxClipboardPathCount) return {};
        CFDataRef raw = nullptr;
        const OSStatus status = PasteboardCopyItemFlavorData(pboard, item, kFileUrlFlavor(), &raw);
        OwnedCFData buffer(raw);
        if (status != noErr || !buffer || CFDataGetLength(raw) <= 0 ||
            CFDataGetLength(raw) > CFIndex(RemoteFileClipboard::kMaxNativeFileSelectionBytes)) return {};
        CFURLRef url = CFURLCreateWithBytes(kCFAllocatorDefault, CFDataGetBytePtr(raw),
            CFDataGetLength(raw), kCFStringEncodingUTF8, nullptr);
        if (!url) return {};
        std::unique_ptr<const __CFURL, decltype(&CFRelease)> owner(url, CFRelease);
        std::unique_ptr<const __CFString, decltype(&CFRelease)> scheme(CFURLCopyScheme(url), CFRelease);
        std::unique_ptr<const __CFString, decltype(&CFRelease)> host(CFURLCopyHostName(url), CFRelease);
        if (!scheme || !CFEqual(scheme.get(), CFSTR("file")) ||
            (host && CFStringGetLength(host.get()) &&
             CFStringCompare(host.get(), CFSTR("localhost"), kCFCompareCaseInsensitive) != kCFCompareEqualTo))
            return {};
        UInt8 pathBuffer[PATH_MAX];
        if (!CFURLGetFileSystemRepresentation(url, true, pathBuffer, sizeof(pathBuffer))) return {};
        const std::string path(reinterpret_cast<const char*>(pathBuffer));
        if (!RemoteFileClipboard::validatePathUtf8ForAppend(paths.size(), bytes, path)) return {};
        bytes += path.size();
        paths.push_back(barrier::fs::u8path(path));
    }
    return paths;
}

// Carbon may assign 1-based indexes to items it enumerates. Keep our
// explicit file IDs separate from that range and the preview item's ID.
PasteboardItemID fileItem(std::size_t index)
{
    return reinterpret_cast<PasteboardItemID>(RemoteFileClipboard::kMaxClipboardPathCount + 1 + index);
}

bool writeFileUrls(PasteboardRef pboard, const std::vector<barrier::fs::path>& paths)
{
    for (size_t i = 0; i < paths.size(); ++i) {
        const std::string utf8Path = paths[i].u8string();
        CFURLRef url = CFURLCreateFromFileSystemRepresentation(
            kCFAllocatorDefault,
            reinterpret_cast<const UInt8*>(utf8Path.data()),
            utf8Path.size(),
            false);
        if (url == NULL) {
            return false;
        }

        CFStringRef urlString = CFURLGetString(url);
        const std::string utf8Url = utf8FromCFString(urlString);
        CFRelease(url);
        if (utf8Url.empty()) {
            return false;
        }

        CFDataRef dataRef = CFDataCreate(
            kCFAllocatorDefault,
            reinterpret_cast<const UInt8*>(utf8Url.data()),
            utf8Url.size());
        if (dataRef == NULL) {
            return false;
        }

        const OSStatus status = PasteboardPutItemFlavor(
            pboard,
            fileItem(i),
            kFileUrlFlavor(),
            dataRef,
            kPasteboardFlavorNoFlags);
        CFRelease(dataRef);
        if (status != noErr) {
            return false;
        }
    }

    return true;
}

} // namespace

//
// OSXClipboard
//

OSXClipboard::OSXClipboard(CFStringRef pasteboardName) :
    m_time(0),
    m_pboard(NULL)
{
    std::lock_guard<std::recursive_mutex> lock(pasteboardMutex);
    m_converters.push_back(std::make_unique<OSXClipboardHTMLConverter>());
    m_converters.push_back(std::make_unique<OSXClipboardBMPConverter>());
    m_converters.push_back(std::make_unique<OSXClipboardPNGConverter>());
    m_converters.push_back(std::make_unique<NativeUtf8Text>());
    m_converters.push_back(std::make_unique<OSXClipboardUTF16Converter>());
    m_converters.push_back(std::make_unique<OSXClipboardTextConverter>());



    OSStatus createErr = PasteboardCreate(pasteboardName, &m_pboard);
    if (createErr != noErr) {
        LOG((CLOG_DEBUG "failed to create clipboard reference: error %i", createErr));
        LOG((CLOG_ERR "unable to connect to pasteboard, clipboard sharing disabled", createErr));
        if (m_pboard != NULL) {
            CFRelease(m_pboard);
            m_pboard = NULL;
        }
        return;

    }

    // PasteboardSynchronize returns flags, not an OSStatus error code.
    PasteboardSynchronize(m_pboard);
}

OSXClipboard::~OSXClipboard()
{
    std::lock_guard<std::recursive_mutex> lock(pasteboardMutex);
    clearConverters();
    if (m_pboard != NULL) {
        CFRelease(m_pboard);
    }
}

bool
OSXClipboard::copyTo(IClipboard* dst) const
{
    std::lock_guard<std::recursive_mutex> lock(pasteboardMutex);
    m_readTimings = {};
    m_textReadFailed = false;
    assert(dst != NULL);
    const Time time = getTime();
    if (!open(time)) {
        return false;
    }
    // Keep the same open/empty/close contract as IClipboard::copy, including
    // closing both clipboards if a format read or allocation throws.
    struct CloseClipboard {
        const IClipboard* clipboard;
        ~CloseClipboard() { clipboard->close(); }
    } closeSource{this};
    if (!dst->open(time)) {
        return false;
    }
    CloseClipboard closeDestination{dst};
    if (!dst->empty()) {
        return false;
    }

    // The PNG converter returns empty on read/format failure. Only a
    // successfully read PNG can replace the redundant BMP representation:
    // some macOS providers regenerate BMP padding on each read, making an
    // unchanged image appear to be a new clipboard and cancelling its send.
    const std::string png = has(kPNG) ? get(kPNG) : std::string();
    if (!png.empty()) {
        dst->add(kPNG, png);
    }
    bool havePayload = !png.empty();
    for (SInt32 format = 0; format != kNumFormats; ++format) {
        const EFormat eFormat = static_cast<EFormat>(format);
        if (eFormat == kPNG || (eFormat == kBitmap && !png.empty())) {
            continue;
        }
        if (has(eFormat)) {
            const auto payload = get(eFormat);
            if (eFormat == kFileList && payload.empty()) return false;
            if (eFormat == kText && m_textReadFailed) continue;
            havePayload |= !payload.empty();
            dst->add(eFormat, payload);
        }
    }
    // A failed promise is not an intentional empty string. Still accept an
    // independent file or image when its optional text flavor is unavailable.
    return !m_textReadFailed || havePayload;
}

    bool
OSXClipboard::empty()
{
    std::lock_guard<std::recursive_mutex> lock(pasteboardMutex);
    m_writeFailed = false;
    m_writtenFlavors.clear();
    LOG((CLOG_DEBUG "emptying clipboard"));
    if (m_pboard == NULL)
        return false;

    OSStatus err = PasteboardClear(m_pboard);
    if (err != noErr) {
        LOG((CLOG_DEBUG "failed to clear clipboard: error %i", err));
        return false;
    }

    return true;
}

    bool
OSXClipboard::synchronize()
{
    std::lock_guard<std::recursive_mutex> lock(pasteboardMutex);
    if (m_pboard == NULL)
        return false;

    PasteboardSyncFlags flags = PasteboardSynchronize(m_pboard);

    if (flags & kPasteboardModified) {
        return true;
    }
    return false;
}

void OSXClipboard::add(EFormat format, const std::string& data)
{
    std::lock_guard<std::recursive_mutex> lock(pasteboardMutex);
    if (m_pboard == NULL) {
        m_writeFailed = true;
        return;
    }

    if (format == IClipboard::kFileList) {
        RemoteFileClipboard::Data payload;
        if (RemoteFileClipboard::parse(data, payload) &&
            payload.mode == RemoteFileClipboard::Mode::MaterializedPaths) {
            const bool written = writeFileUrls(m_pboard, payload.paths);
            m_writeFailed = !written || m_writeFailed;
            if (written) {
                for (std::size_t i = 0; i < payload.paths.size(); ++i)
                    m_writtenFlavors.push_back({fileItem(i), kFileUrlFlavor()});
            }
        }
        else {
            m_writeFailed = true;
        }
        return;
    }

    LOG((CLOG_DEBUG "add %d bytes to clipboard format: %d", data.size(), format));
    if (format == IClipboard::kText) {
        LOG((CLOG_DEBUG " format of data to be added to clipboard was kText"));
    }
    else if (format == IClipboard::kBitmap) {
        LOG((CLOG_DEBUG " format of data to be added to clipboard was kBitmap"));
    }
    else if (format == IClipboard::kHTML) {
        LOG((CLOG_DEBUG " format of data to be added to clipboard was kHTML"));
    }
    else if (format == IClipboard::kPNG) {
        LOG((CLOG_DEBUG " format of data to be added to clipboard was kPNG"));
    }

    for (ConverterList::const_iterator index = m_converters.begin();
            index != m_converters.end(); ++index) {

        IOSXClipboardConverter* converter = index->get();

        // skip converters for other formats
        if (converter->getFormat() == format) {
            CFStringRef flavorType = converter->getOSXFormat();
            std::string osXData = converter->fromIClipboard(data);
            // Locale text is only a compatibility representation. If it
            // cannot round-trip exactly, keep the UTF-8 and UTF-16 flavors.
            if (format == IClipboard::kText && CFEqual(flavorType, CFSTR("public.plain-text")) &&
                converter->toIClipboard(osXData) != data) continue;
            if (osXData.empty() && !data.empty()) {
                m_writeFailed = true;
                continue;
            }
            OwnedCFData dataRef(CFDataCreate(kCFAllocatorDefault,
                reinterpret_cast<const UInt8*>(osXData.data()), osXData.size()));
            if (!dataRef) {
                m_writeFailed = true;
                LOG((CLOG_WARN "could not allocate clipboard flavor data"));
                continue;
            }
            PasteboardItemID itemID = reinterpret_cast<PasteboardItemID>(std::uintptr_t{1});

            const OSStatus status = PasteboardPutItemFlavor(
                m_pboard,
                itemID,
                flavorType,
                dataRef.get(),
                kPasteboardFlavorNoFlags);
            if (status != noErr) {
                m_writeFailed = true;
                LOG((CLOG_WARN "could not publish clipboard flavor: error %i", status));
                continue;
            }
            m_writtenFlavors.push_back({itemID, flavorType});

            LOG((CLOG_DEBUG "added %d bytes to clipboard format: %d", data.size(), format));
        }

    }
}

bool
OSXClipboard::open(Time time) const
{
    std::lock_guard<std::recursive_mutex> lock(pasteboardMutex);
    if (m_pboard == NULL)
        return false;

    LOG((CLOG_DEBUG "opening clipboard"));
    m_time = time;
    return true;
}

void
OSXClipboard::close() const
{
    LOG((CLOG_DEBUG "closing clipboard"));
    /* not needed */
}

IClipboard::Time
OSXClipboard::getTime() const
{
    return m_time;
}

bool
OSXClipboard::has(EFormat format) const
{
    std::lock_guard<std::recursive_mutex> lock(pasteboardMutex);
    if (m_pboard == NULL)
        return false;

    if (format == IClipboard::kFileList) {
        const auto began = ClipboardClock::now();
        const bool result = hasFileUrls(m_pboard);
        m_readTimings.nativeReadMilliseconds += elapsedMilliseconds(began);
        return result;
    }

    PasteboardItemID item = nullptr;
    if (PasteboardGetItemIdentifier(m_pboard, (CFIndex) 1, &item) != noErr) {
        return false;
    }

    for (ConverterList::const_iterator index = m_converters.begin();
            index != m_converters.end(); ++index) {
        IOSXClipboardConverter* converter = index->get();
        if (converter->getFormat() == format) {
            PasteboardFlavorFlags flags;
            CFStringRef type = converter->getOSXFormat();

            OSStatus res;

            if ((res = PasteboardGetItemFlavorFlags(m_pboard, item, type, &flags)) == noErr) {
                return true;
            }
        }
    }

    return false;
}

std::string OSXClipboard::get(EFormat format) const
{
    std::lock_guard<std::recursive_mutex> lock(pasteboardMutex);
    if (format == kText) m_textReadFailed = true;
    CFStringRef type;
    PasteboardItemID item = nullptr;
    std::string result;

    if (m_pboard == NULL)
        return result;

    if (format == IClipboard::kFileList) {
        const auto began = ClipboardClock::now();
        RemoteFileClipboard::Data payload;
        payload.mode = RemoteFileClipboard::Mode::SourcePaths;
        payload.paths = readFileUrls(m_pboard);
        m_readTimings.nativeReadMilliseconds += elapsedMilliseconds(began);
        return payload.paths.empty() ? std::string() : RemoteFileClipboard::serialize(payload);
    }

    if (PasteboardGetItemIdentifier(m_pboard, (CFIndex) 1, &item) != noErr) {
        return result;
    }


    // find the converter for the first clipboard format we can handle
    IOSXClipboardConverter* converter = NULL;
    for (ConverterList::const_iterator index = m_converters.begin();
            index != m_converters.end(); ++index) {
        converter = index->get();

        PasteboardFlavorFlags flags;
        type = converter->getOSXFormat();

        if (converter->getFormat() == format &&
                PasteboardGetItemFlavorFlags(m_pboard, item, type, &flags) == noErr) {
            break;
        }
        converter = NULL;
    }

    // if no converter then we don't recognize any formats
    if (converter == NULL) {
        LOG((CLOG_DEBUG "Unable to find converter for data"));
        return result;
    }

    // get the clipboard data.
    CFDataRef buffer = NULL;
    const auto readBegan = ClipboardClock::now();
    const OSStatus status = PasteboardCopyItemFlavorData(m_pboard, item, type, &buffer);
    m_readTimings.nativeReadMilliseconds += elapsedMilliseconds(readBegan);
    OwnedCFData ownedBuffer(buffer);
    if (status != noErr || !ownedBuffer) {
        LOG((CLOG_DEBUG "could not read clipboard flavor: error %i", status));
        return result;
    }
    try {
        const CFIndex length = CFDataGetLength(ownedBuffer.get());
        if (length > 0) {
            result.assign(reinterpret_cast<const char*>(CFDataGetBytePtr(ownedBuffer.get())),
                          static_cast<size_t>(length));
        }
    }
    catch (...) {
        LOG((CLOG_DEBUG "unknown exception in OSXClipboard::get"));
        RETHROW_XTHREAD
    }

    const auto conversionBegan = ClipboardClock::now();
    auto converted = converter->toIClipboard(result);
    if (format == kText) m_textReadFailed = !result.empty() && converted.empty();
    m_readTimings.conversionMilliseconds += elapsedMilliseconds(conversionBegan);
    return converted;
}

OSXClipboard::PublishResult
OSXClipboard::publish(const IClipboard* src, const std::function<bool()>& stillCurrent,
                      PublishTimings* timings, bool* observedLocalChange)
{
    std::lock_guard<std::recursive_mutex> lock(pasteboardMutex);
    if (timings) *timings = {};
    if (observedLocalChange) *observedLocalChange = false;
    const auto preparationBegan = ClipboardClock::now();
    const auto changed = [&] {
        const bool result = synchronize();
        if (result && observedLocalChange) *observedLocalChange = true;
        return result;
    };
    if (m_pboard == nullptr) return PublishResult::Failed;
    // Preserve a local copy made while the remote publication was queued.
    if (changed() || !stillCurrent()) return PublishResult::Superseded;

    OSXClipboard staged(kPasteboardUniqueName);
    if (!Clipboard::copy(&staged, src) || staged.m_writeFailed) {
        LOG((CLOG_WARN "macOS clipboard preparation failed while converting source formats"));
        return PublishResult::Failed;
    }
    // A pasteboard can expose synthesized flavors and remap enumerated
    // item identifiers. Prepare exactly the pairs we wrote, in selection
    // order. A missing item aborts before the live clipboard is cleared.
    std::vector<OwnedCFData> buffers;
    buffers.reserve(staged.m_writtenFlavors.size());
    for (const auto& flavor : staged.m_writtenFlavors) {
        CFDataRef data = nullptr;
        const auto status = PasteboardCopyItemFlavorData(staged.m_pboard, flavor.item, flavor.type, &data);
        buffers.emplace_back(data);
        if (status != noErr || !data) {
            LOG((CLOG_WARN "macOS clipboard preparation could not read staged flavor %s: error=%d",
                utf8FromCFString(flavor.type).c_str(), status));
            return PublishResult::Failed;
        }
    }
    // This final check admits an indivisible native commit. Cancellation after
    // admission suppresses its completion but cannot interrupt it safely after
    // Clear. New remote publications remain ordered by the single worker.
    // Neither conversions nor large allocations occur after this check.
    // Carbon has no compare-and-swap operation; native errors below are still
    // checked if another process takes ownership during the final writes.
    if (timings) timings->preparationMilliseconds = elapsedMilliseconds(preparationBegan);
    if (changed() || !stillCurrent()) return PublishResult::Superseded;
    struct CommitTiming {
        PublishTimings* timings;
        ClipboardClock::time_point began;
        ~CommitTiming() { if (timings) timings->commitMilliseconds = elapsedMilliseconds(began); }
    } commitTiming{timings, ClipboardClock::now()};
    if (!empty()) return PublishResult::Failed;
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        const auto& flavor = staged.m_writtenFlavors[i];
        if (PasteboardPutItemFlavor(m_pboard, flavor.item, flavor.type,
                buffers[i].get(), kPasteboardFlavorNoFlags) != noErr) {
            // Consume our partial write without mistaking it for a fresh local
            // copy. A real external change still wins and must be exported.
            return changed() ? PublishResult::Superseded : PublishResult::FailedAfterCommit;
        }
    }
    return changed() ? PublishResult::Superseded : PublishResult::Succeeded;
}

    void
OSXClipboard::clearConverters()
{
    m_converters.clear();
}
