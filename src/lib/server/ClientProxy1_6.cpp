/*
 * barrier -- mouse and keyboard sharing utility
 * Copyright (C) 2015-2016 Symless Ltd.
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

#include "server/ClientProxy1_6.h"

#include "server/Server.h"
#include "barrier/ProtocolUtil.h"
#include "barrier/StreamChunker.h"
#include "barrier/ClipboardChunk.h"
#include "barrier/Clipboard.h"
#include "barrier/BulkChannel.h"
#include "barrier/RemoteFileClipboard.h"
#include "io/IStream.h"
#include "base/TMethodEventJob.h"
#include "base/Log.h"
#include "mt/Thread.h"
#include "mt/ThreadShutdown.h"

#include <cstdlib>

namespace {

const size_t kSynchronousClipboardSendLimit = 256 * 1024;

}

//
// ClientProxy1_6
//

ClientProxy1_6::ClientProxy1_6(const std::string& name, barrier::IStream* stream, Server* server,
                               IEventQueue* events) :
    ClientProxy1_5(name, stream, server, events),
    m_events(events),
    m_clipboardSendThread(NULL),
    m_clipboardSendId(kClipboardEnd),
    m_clipboardSendSucceeded(false),
    m_clipboardSendResultAvailable(false),
    m_clipboardSendAttempt(),
    m_nextClipboardSendAttempt(0),
    m_latestClipboardSendAttempt(),
    m_clipboardBulkChannel(),
    m_clipboardSendStream(stream),
    m_clipboardSendRetryTimer(NULL)
{
    m_events->adoptHandler(m_events->forClipboard().clipboardSending(),
                                this,
                                new TMethodEventJob<ClientProxy1_6>(this,
                                    &ClientProxy1_6::handleClipboardSendingEvent));
}

ClientProxy1_6::~ClientProxy1_6()
{
    cleanupClipboardSendRetry();
    if (!cleanupClipboardSendThread(true) && m_clipboardSendThread != NULL) {
        barrier::waitForFinalThreadShutdown(
            "server clipboard sender",
            barrier::kFinalThreadShutdownDeadlineSeconds,
            [this](double timeout) {
                return m_clipboardSendThread->wait(timeout);
            });
        delete m_clipboardSendThread;
        m_clipboardSendThread = NULL;
        m_clipboardChunker.reset();
    }
    m_events->removeHandler(m_events->forClipboard().clipboardSending(), this);
}

void
ClientProxy1_6::setClipboardDirty(ClipboardID id, bool dirty)
{
    if (id >= kClipboardEnd) return;
    // Server marks every destination when ownership or payload changes.
    // An earlier async completion cannot clear this revision, and an
    // inactive screen must not replay the prior bytes on bulk attachment.
    m_latestClipboardSendAttempt[id] = 0;
    m_cachedForSend[id] = false;
    ClientProxy1_5::setClipboardDirty(id, dirty);
}

void
ClientProxy1_6::setClipboard(ClipboardID id, const IClipboard* clipboard)
{
    if (id >= kClipboardEnd || !clipboard) return;
    if (m_server != NULL && !m_server->clipboardAllowed(this)) return;
    // ignore if this clipboard is already clean
    if (m_clipboard[id].m_dirty) {
        if (!cleanupClipboardSendThread(false)) {
            if (m_clipboardSendThread) {
                // The sender owns immutable bytes. Retain a newer snapshot
                // before its caller goes away. A repeated request for the
                // same revision must not cancel an ongoing transfer.
                if (!m_cachedForSend[id]) {
                    m_cachedForSend[id] = Clipboard::copy(&m_clipboard[id].m_clipboard, clipboard);
                    if (m_cachedForSend[id] && m_clipboardSendId == id && m_clipboardChunker)
                        m_clipboardChunker->interruptFile();
                }
                scheduleClipboardSendRetry();
            }
            return;
        }
        if (!m_clipboard[id].m_dirty) {
            return;
        }
        if (id == kClipboardClipboard &&
            RemoteFileClipboard::containsFileList(*clipboard) &&
            !supportsTransactionalFileTransfer()) {
            LOG((CLOG_WARN
                "not sending file clipboard metadata to legacy client \"%s\"",
                getName().c_str()));
            m_clipboard[id].m_dirty = false;
            return;
        }

        m_cachedForSend[id] = Clipboard::copy(&m_clipboard[id].m_clipboard, clipboard);
        if (!m_cachedForSend[id]) return;

        std::shared_ptr<const std::string> data(
            new std::string(m_clipboard[id].m_clipboard.marshall()));

        size_t size = data->size();
        LOG((CLOG_DEBUG "sending clipboard %d to \"%s\"", id, getName().c_str()));

        // Deployed receivers use a single clipboard assembler. Splitting
        // small PRIMARY snapshots onto control while file/image snapshots
        // use bulk lets one stream's start erase the other's in-flight data.
        // Keep every clipboard ID on the same FIFO, including before the
        // initial bulk attachment (which will retry the dirty snapshot).
        const bool requiresBulk = supportsBulkChannel();
        m_clipboardBulkChannel = requiresBulk ? acquireBulkChannel() :
            std::shared_ptr<barrier::BulkChannel>();
        if (requiresBulk && supportsBulkChannel() && !m_clipboardBulkChannel) {
            m_clipboardSendStream = getStream();
            LOG((CLOG_WARN
                "clipboard %d for \"%s\" deferred because the required bulk channel is unavailable",
                id, getName().c_str()));
            return;
        }
        m_clipboardSendStream = m_clipboardBulkChannel ?
            m_clipboardBulkChannel->getStream() : getStream();

        ++m_nextClipboardSendAttempt;
        if (m_nextClipboardSendAttempt == 0) {
            ++m_nextClipboardSendAttempt;
        }
        std::shared_ptr<barrier::ClipboardSendAttempt> attempt(
            new barrier::ClipboardSendAttempt(id, m_nextClipboardSendAttempt));
        m_latestClipboardSendAttempt[id] = m_nextClipboardSendAttempt;

        if (data->size() <= kSynchronousClipboardSendLimit) {
            if (!StreamChunker::sendClipboard(*data, size, id, 0, m_events, this,
                                              m_clipboardSendStream,
                                              m_clipboardBulkChannel,
                                              attempt)) {
                LOG((CLOG_WARN "clipboard %d was not fully queued for \"%s\"", id, getName().c_str()));
                m_clipboardBulkChannel.reset();
                m_clipboardSendStream = getStream();
                return;
            }
            m_clipboard[id].m_dirty = false;
            m_clipboardBulkChannel.reset();
            m_clipboardSendStream = getStream();
            return;
        }

        std::shared_ptr<StreamChunker> chunker = std::make_shared<StreamChunker>();
        m_clipboardChunker = chunker;
        m_clipboardSendId = id;
        m_clipboardSendSucceeded = false;
        m_clipboardSendResultAvailable = false;
        m_clipboardSendAttempt = attempt;
        m_clipboardSendThread = new Thread([this, data, id, chunker]() {
            sendClipboardThread(data, id, chunker);
        });
        scheduleClipboardSendRetry();
    }
}

void
ClientProxy1_6::retryOneDirtyClipboard()
{
    if (m_server != NULL && !m_server->clipboardAllowed(this)) {
        // Bulk attachment and retry timers bypass Server's active-screen
        // routing. Honor the same policy before replaying their cached data.
        if (!cleanupClipboardSendThread(true)) scheduleClipboardSendRetry();
        for (auto& clipboard : m_clipboard) clipboard.m_dirty = false;
        return;
    }
    if (!cleanupClipboardSendThread(false)) {
        scheduleClipboardSendRetry();
        return;
    }

    ClipboardID retryId = kClipboardEnd;
    if (m_clipboard[kClipboardClipboard].m_dirty && m_cachedForSend[kClipboardClipboard]) {
        retryId = kClipboardClipboard;
    }
    else {
        for (ClipboardID id = 0; id < kClipboardEnd; ++id) {
            if (m_clipboard[id].m_dirty && m_cachedForSend[id]) {
                retryId = id;
                break;
            }
        }
    }
    if (retryId == kClipboardEnd) {
        return;
    }

    Clipboard snapshot;
    Clipboard::copy(&snapshot, &m_clipboard[retryId].m_clipboard);
    setClipboard(retryId, &snapshot);
    if (m_clipboardSendThread != NULL) {
        scheduleClipboardSendRetry();
    }
    else if (!m_clipboard[retryId].m_dirty) {
        for (ClipboardID id = 0; id < kClipboardEnd; ++id) {
            if (m_clipboard[id].m_dirty && m_cachedForSend[id]) scheduleClipboardSendRetry();
        }
    }
}

bool
ClientProxy1_6::queueFileClipboardMetadata(const IClipboard* clipboard)
{
    if ((m_server != NULL && !m_server->clipboardAllowed(this)) ||
        clipboard == NULL || !supportsTransactionalFileTransfer() ||
        !cleanupClipboardSendThread(false)) {
        return false;
    }
    RemoteFileClipboard::Data metadata;
    if (!RemoteFileClipboard::readFromClipboard(*clipboard, metadata) ||
        metadata.mode != RemoteFileClipboard::Mode::SourcePaths) {
        return false;
    }
    const std::shared_ptr<barrier::BulkChannel> channel = acquireBulkChannel();
    if (supportsBulkChannel() && !channel) {
        return false;
    }
    const String data = IClipboard::marshall(clipboard);
    ++m_nextClipboardSendAttempt;
    if (m_nextClipboardSendAttempt == 0) {
        ++m_nextClipboardSendAttempt;
    }
    const std::shared_ptr<barrier::ClipboardSendAttempt> attempt(
        new barrier::ClipboardSendAttempt(kClipboardClipboard, m_nextClipboardSendAttempt));
    m_latestClipboardSendAttempt[kClipboardClipboard] = m_nextClipboardSendAttempt;
    // File metadata is bounded by the path-list limits. Queue it without
    // waiting on socket backpressure; the package worker starts only after
    // this complete sequence has entered the event queue. Both use bulk FIFO.
    if (!StreamChunker::sendClipboard(data, data.size(), kClipboardClipboard, 0,
            m_events, this, channel ? channel->getStream() : getStream(),
            channel, attempt)) {
        return false;
    }
    m_cachedForSend[kClipboardClipboard] =
        Clipboard::copy(&m_clipboard[kClipboardClipboard].m_clipboard, clipboard);
    m_clipboard[kClipboardClipboard].m_dirty = false;
    return true;
}

void
ClientProxy1_6::scheduleClipboardSendRetry()
{
    if (m_clipboardSendRetryTimer != NULL) {
        return;
    }
    // A timer addressed to the proxy would go to the heartbeat handler.
    m_clipboardSendRetryTimer = m_events->newOneShotTimer(0.01, nullptr);
    if (m_clipboardSendRetryTimer != NULL) {
        m_events->adoptHandler(Event::kTimer, m_clipboardSendRetryTimer,
            new TMethodEventJob<ClientProxy1_6>(
                this, &ClientProxy1_6::handleClipboardSendRetry));
    }
}

void
ClientProxy1_6::cleanupClipboardSendRetry()
{
    if (m_clipboardSendRetryTimer == NULL) {
        return;
    }
    EventQueueTimer* timer = m_clipboardSendRetryTimer;
    m_clipboardSendRetryTimer = NULL;
    m_events->removeHandler(Event::kTimer, timer);
    m_events->deleteTimer(timer);
}

void
ClientProxy1_6::handleClipboardSendRetry(const Event&, void*)
{
    cleanupClipboardSendRetry();
    retryOneDirtyClipboard();
}

void
ClientProxy1_6::sendClipboardThread(const std::shared_ptr<const std::string>& data,
                                    ClipboardID id,
                                    const std::shared_ptr<StreamChunker>& chunker)
{
    const bool sent = chunker->sendClipboardData(
            *data, data->size(), id, 0, m_events, this, m_clipboardSendStream,
            m_clipboardBulkChannel, m_clipboardSendAttempt);
    m_clipboardSendSucceeded = sent &&
        (!m_clipboardSendAttempt || !m_clipboardSendAttempt->failed());
    m_clipboardSendResultAvailable = true;
    if (!sent) {
        LOG((CLOG_WARN "clipboard %d was not fully queued for \"%s\"", id, getName().c_str()));
    }
}

bool
ClientProxy1_6::cleanupClipboardSendThread(bool cancel)
{
    if (cancel && m_clipboardChunker) {
        m_clipboardChunker->interruptFile();
    }

    if (m_clipboardSendThread != NULL) {
        if (!m_clipboardSendThread->wait(0.0)) {
            if (cancel) {
                LOG((CLOG_DEBUG "requesting asynchronous clipboard sender cancellation for \"%s\"",
                    getName().c_str()));
                m_clipboardSendThread->cancel();
                m_clipboardSendThread->unblockPollSocket();
            }
            return false;
        }
        if (m_clipboardSendResultAvailable && m_clipboardSendId < kClipboardEnd &&
            m_clipboardSendAttempt &&
            m_latestClipboardSendAttempt[m_clipboardSendId] == m_clipboardSendAttempt->attemptId()) {
            const bool routeFailed = m_clipboardSendAttempt->failed();
            m_clipboard[m_clipboardSendId].m_dirty =
                !m_clipboardSendSucceeded || routeFailed;
        }
        delete m_clipboardSendThread;
        m_clipboardSendThread = NULL;
        m_clipboardSendId = kClipboardEnd;
        m_clipboardSendSucceeded = false;
        m_clipboardSendResultAvailable = false;
    }

    m_clipboardChunker.reset();
    m_clipboardSendAttempt.reset();
    m_clipboardBulkChannel.reset();
    m_clipboardSendStream = getStream();
    return true;
}

void
ClientProxy1_6::handleBulkSendDisconnected(
    barrier::BulkChannel* channel)
{
    const std::shared_ptr<barrier::BulkChannel> receiveChannel =
        m_clipboardReceiveBulkChannel.lock();
    if (receiveChannel && receiveChannel.get() == channel) {
        m_bulkClipboardReceiveBuffer.release();
        m_clipboardReceiveBulkChannel.reset();
    }
    if (m_clipboardBulkChannel &&
        m_clipboardBulkChannel.get() == channel && m_clipboardChunker) {
        m_clipboardChunker->interruptFile();
    }
}

void
ClientProxy1_6::handleClipboardSendingEvent(const Event& event, void*)
{
    ClipboardChunk* chunk = static_cast<ClipboardChunk*>(event.getData());
    handleClipboardSendingChunk(chunk);
}

void
ClientProxy1_6::handleClipboardSendingChunk(ClipboardChunk* chunk)
{
    if (chunk == NULL) {
        return;
    }
    if ((m_server != NULL && !m_server->clipboardAllowed(this)) ||
        !chunk->isSendRouteActive()) {
        chunk->failSendAttempt();
        const std::shared_ptr<barrier::ClipboardSendAttempt> attempt =
            chunk->getSendAttempt();
        const ClipboardID id = chunk->getClipboardId();
        if (attempt && id < kClipboardEnd && attempt->id() == id &&
            m_latestClipboardSendAttempt[id] == attempt->attemptId()) {
            m_clipboard[id].m_dirty = true;
            if (m_clipboardSendAttempt == attempt && m_clipboardChunker)
                m_clipboardChunker->interruptFile();
        }
        return;
    }
    try {
        ClipboardChunk::send(chunk->getSendStream(getStream()), chunk);
    }
    catch (...) {
        chunk->failSendAttempt();
        const std::shared_ptr<barrier::ClipboardSendAttempt> attempt =
            chunk->getSendAttempt();
        const ClipboardID id = chunk->getClipboardId();
        if (attempt && id < kClipboardEnd && attempt->id() == id &&
            m_latestClipboardSendAttempt[id] == attempt->attemptId()) {
            m_clipboard[id].m_dirty = true;
        }
        throw;
    }
}

bool
ClientProxy1_6::recvClipboard()
{
    return recvClipboard(getStream());
}

bool
ClientProxy1_6::recvClipboard(barrier::IStream* stream)
{
    // parse message
    ClipboardID id;
    UInt32 seq;

    ClipboardChunk::ReceiveBuffer* receiveBuffer = &m_clipboardReceiveBuffer;
    if (stream != getStream()) {
        const std::shared_ptr<barrier::BulkChannel> channel = acquireBulkChannel();
        if (!channel || channel->getStream() != stream) {
            return false;
        }
        if (m_clipboardReceiveBulkChannel.lock() != channel) {
            m_bulkClipboardReceiveBuffer.release();
            m_clipboardReceiveBulkChannel = channel;
        }
        receiveBuffer = &m_bulkClipboardReceiveBuffer;
    }
    // Older clients still send tiny selections on control and file metadata
    // on bulk. Their independent arrival order must not share assembly state.
    ClipboardChunk::ReceiveBuffer& buffer = *receiveBuffer;
    int r = ClipboardChunk::assemble(stream, buffer, id, seq);

    if (r == kStart) {
        size_t size = buffer.expectedSize;
        LOG((CLOG_DEBUG "receiving clipboard %d size=%d", id, size));
    }
    else if (r == kFinish) {
        LOG((CLOG_DEBUG "received client \"%s\" clipboard %d seqnum=%d, size=%d",
                getName().c_str(), id, seq, buffer.data.size()));
        if (!Clipboard::isValidMarshalled(buffer.data)) {
            LOG((CLOG_ERR
                "rejected malformed clipboard payload from client \"%s\"",
                getName().c_str()));
            buffer.release();
            return false;
        }
        // save clipboard
        m_clipboard[id].m_clipboard.unmarshall(buffer.data, 0);
        m_clipboard[id].m_sequenceNumber = seq;
        buffer.release();

        // notify
        ClipboardInfo* info = (ClipboardInfo*)malloc(sizeof(ClipboardInfo));
        info->m_id = id;
        info->m_sequenceNumber = seq;
        m_events->addEvent(Event(m_events->forClipboard().clipboardChanged(),
                                 getEventTarget(), info));
    }

    return true;
}
