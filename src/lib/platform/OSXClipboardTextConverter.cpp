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

#include "platform/OSXClipboardTextConverter.h"

#include "base/Unicode.h"

//
// OSXClipboardTextConverter
//

OSXClipboardTextConverter::OSXClipboardTextConverter()
{
    // do nothing
}

OSXClipboardTextConverter::~OSXClipboardTextConverter()
{
    // do nothing
}

CFStringRef
OSXClipboardTextConverter::getOSXFormat() const
{
    return CFSTR("public.plain-text");
}

std::string OSXClipboardTextConverter::convertString(const std::string& data,
                                                     CFStringEncoding fromEncoding,
                                                     CFStringEncoding toEncoding)
{
    if (data.empty()) return {};
    std::unique_ptr<const __CFString, decltype(&CFRelease)> value(
        CFStringCreateWithBytes(kCFAllocatorDefault,
            reinterpret_cast<const UInt8*>(data.data()), data.size(), fromEncoding, false),
        CFRelease);
    if (!value) return {};
    const CFRange range = CFRangeMake(0, CFStringGetLength(value.get()));
    CFIndex size = 0;
    // A legacy encoding can represent only a prefix of a Unicode string.
    // A partial conversion must never be offered to another application.
    if (CFStringGetBytes(value.get(), range, toEncoding, 0, false, nullptr, 0, &size)
            != range.length || size <= 0) return {};
    std::string result(static_cast<std::size_t>(size), '\0');
    CFIndex written = 0;
    if (CFStringGetBytes(value.get(), range, toEncoding, 0, false,
            reinterpret_cast<UInt8*>(&result[0]), size, &written) != range.length ||
        written != size) return {};
    return result;
}

std::string OSXClipboardTextConverter::doFromIClipboard(const std::string& data) const
{
    return convertString(data, kCFStringEncodingUTF8,
                            CFStringGetSystemEncoding());
}

std::string OSXClipboardTextConverter::doToIClipboard(const std::string& data) const
{
    return convertString(data, CFStringGetSystemEncoding(),
                            kCFStringEncodingUTF8);
}
