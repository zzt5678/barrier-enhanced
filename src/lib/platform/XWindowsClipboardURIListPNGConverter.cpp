/*
 * barrier -- mouse and keyboard sharing utility
 * Copyright (C) 2026 Barrier Contributors
 *
 * This package is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * found in the file LICENSE that should have accompanied this file.
 */

#include "platform/XWindowsClipboardURIListPNGConverter.h"

#include "base/Log.h"
#include "barrier/RemoteFileClipboard.h"
#include "io/filesystem.h"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace {

const size_t kMaxUriImageBytes = 64 * 1024 * 1024;

bool isHex(char c)
{
    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return 0;
}

std::string percentDecode(const std::string& value)
{
    std::string result;
    result.reserve(value.size());

    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '%' && i + 2 < value.size() &&
            isHex(value[i + 1]) && isHex(value[i + 2])) {
            result.push_back(static_cast<char>((hexValue(value[i + 1]) << 4) |
                                               hexValue(value[i + 2])));
            i += 2;
        }
        else {
            result.push_back(value[i]);
        }
    }

    return result;
}

std::string trimLine(std::string line)
{
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' ||
                             line.back() == ' ' || line.back() == '\t')) {
        line.pop_back();
    }
    return line;
}

std::string singleLocalFileFromUriList(const std::string& uriList)
{
    if (uriList.size() > RemoteFileClipboard::kMaxNativeFileSelectionBytes) return {};
    std::istringstream lines(uriList);
    std::string line, selected;
    while (std::getline(lines, line)) {
        line = trimLine(line);
        if (line.empty() || line[0] == '#') continue;
        if (!selected.empty() || line.compare(0, 7, "file://") != 0) return {};
        std::string path = line.substr(7);
        if (path.compare(0, 10, "localhost/") == 0) path.erase(0, 9);
        if (path.empty() || path.front() != '/') return {};
        selected = percentDecode(path);
        if (!RemoteFileClipboard::validatePathUtf8ForAppend(0, 0, selected)) return {};
    }
    return selected;
}

bool looksLikePng(const std::string& data)
{
    // PNG signature (RFC 2083): bytes 0-3 are fixed (0x89, 'P', 'N', 'G').
    // Bytes 4-7 are a line-ending variant: either CRLF (0x0d 0x0a) or LF (0x0a),
    // followed by 0x1a (SUB) and 0x0a (LF). We only need to check the fixed prefix.
    return data.size() >= 4 &&
           static_cast<unsigned char>(data[0]) == 0x89 &&
           data[1] == 'P' &&
           data[2] == 'N' &&
           data[3] == 'G';
}

std::string stableContentId(const std::string& data)
{
    unsigned long long hash = 1469598103934665603ull;
    for (size_t i = 0; i < data.size(); ++i) {
        hash ^= static_cast<unsigned char>(data[i]);
        hash *= 1099511628211ull;
    }

    std::ostringstream id;
    id << std::hex << hash;
    return id.str();
}

std::string tempDirectory()
{
    const char* tmpdir = std::getenv("TMPDIR");
    if (tmpdir != nullptr && tmpdir[0] != '\0') {
        return tmpdir;
    }
    return "/tmp";
}

std::string encodeFileUriPath(const std::string& path)
{
    static const char hex[] = "0123456789ABCDEF";

    std::string encoded;
    encoded.reserve(path.size());
    for (size_t i = 0; i < path.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(path[i]);
        const bool unreserved =
            (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~' || c == '/';

        if (unreserved) {
            encoded.push_back(static_cast<char>(c));
        }
        else {
            encoded.push_back('%');
            encoded.push_back(hex[c >> 4]);
            encoded.push_back(hex[c & 0x0f]);
        }
    }
    return encoded;
}

std::string writePngUriFile(const std::string& png)
{
    if (!looksLikePng(png) || png.size() > kMaxUriImageBytes) {
        return {};
    }

    // Only publish a complete owner-only file. Repeated format requests
    // must not truncate a previous URI while a file manager is reading it.
    static const std::string folder = [] {
        std::string dir = tempDirectory() + "/weave-images-XXXXXX";
        return ::mkdtemp(&dir[0]) ? dir : std::string();
    }();
    if (folder.empty()) return {};
    const auto path = folder + "/" + stableContentId(png) + ".png";
    std::string stage = folder + "/.writing-XXXXXX";
    const int fd = ::mkstemp(&stage[0]);
    if (fd < 0) return {};
    size_t written = 0;
    while (written < png.size()) {
        const auto n = ::write(fd, png.data() + written, png.size() - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        written += static_cast<size_t>(n);
    }
    const bool complete = ::close(fd) == 0 && written == png.size();
    if (!complete || ::rename(stage.c_str(), path.c_str()) != 0) {
        ::unlink(stage.c_str());
        LOG((CLOG_WARN "could not publish temporary PNG"));
        return {};
    }
    return "file://" + encodeFileUriPath(path) + "\r\n";
}

std::string readPngFile(const std::string& path)
{
    if (path.empty()) {
        return {};
    }

    try {
        const barrier::fs::path imagePath = barrier::fs::u8path(path);
        if (barrier::fs::is_symlink(imagePath) || !barrier::fs::is_regular_file(imagePath)) {
            LOG((CLOG_DEBUG "uri-list image path is not a regular file: %s", path.c_str()));
            return {};
        }

        const auto fileSize = barrier::fs::file_size(imagePath);
        if (fileSize == 0 || fileSize > kMaxUriImageBytes) {
            LOG((CLOG_WARN "uri-list image file skipped because size is %lu bytes: %s",
                 static_cast<unsigned long>(fileSize), path.c_str()));
            return {};
        }

        std::ifstream file;
        barrier::open_utf8_path(file, imagePath, std::ios::in | std::ios::binary);
        if (!file.is_open()) {
            LOG((CLOG_WARN "failed to open uri-list image file: %s", path.c_str()));
            return {};
        }

        // File managers also offer ordinary documents as text/uri-list. Peek
        // at the signature before allocating and reading a potentially large file.
        std::string data(8, '\0');
        if (fileSize < data.size() || !file.read(&data[0], 8) || !looksLikePng(data)) return {};
        data.resize(static_cast<size_t>(fileSize));
        if (data.size() > 8 && !file.read(&data[8], static_cast<std::streamsize>(data.size()-8)))
            return {};
        return data;
    }
    catch (const std::exception& e) {
        LOG((CLOG_WARN "failed to read uri-list image file %s: %s", path.c_str(), e.what()));
        return {};
    }
}

}

XWindowsClipboardURIListPNGConverter::XWindowsClipboardURIListPNGConverter(Display* display) :
    m_atom(XInternAtom(display, "text/uri-list", False))
{
}

XWindowsClipboardURIListPNGConverter::~XWindowsClipboardURIListPNGConverter()
{
}

IClipboard::EFormat
XWindowsClipboardURIListPNGConverter::getFormat() const
{
    return IClipboard::kPNG;
}

Atom
XWindowsClipboardURIListPNGConverter::getAtom() const
{
    return m_atom;
}

int
XWindowsClipboardURIListPNGConverter::getDataSize() const
{
    return 8;
}

std::string
XWindowsClipboardURIListPNGConverter::fromIClipboard(const std::string& png) const
{
    return writePngUriFile(png);
}

std::string
XWindowsClipboardURIListPNGConverter::toIClipboard(const std::string& uriList) const
{
    const std::string path = singleLocalFileFromUriList(uriList);
    std::string png = readPngFile(path);
    if (!png.empty()) {
        LOG((CLOG_INFO "converted uri-list PNG file to image clipboard payload: %s", path.c_str()));
    }
    return png;
}
