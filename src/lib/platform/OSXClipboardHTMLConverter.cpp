/*
 * barrier -- mouse and keyboard sharing utility
 * Copyright (C) 2014-2016 Symless Ltd.
 * Patch by Ryan Chapman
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

#include "platform/OSXClipboardHTMLConverter.h"

#include "base/Unicode.h"
#include "platform/OSXClipboardTextConverter.h"

OSXClipboardHTMLConverter::OSXClipboardHTMLConverter()
{
    // do nothing
}

OSXClipboardHTMLConverter::~OSXClipboardHTMLConverter()
{
    // do nothing
}

IClipboard::EFormat
OSXClipboardHTMLConverter::getFormat() const
{
    return IClipboard::kHTML;
}

CFStringRef
OSXClipboardHTMLConverter::getOSXFormat() const
{
    return CFSTR("public.html");
}

std::string OSXClipboardHTMLConverter::doFromIClipboard(const std::string& data) const
{
    // Keep the wire's Unicode bytes. A locale encoding can stop halfway
    // through an element and silently remove the remainder of the fragment.
    return Unicode::isUTF8(data) ? data : std::string();
}

std::string OSXClipboardHTMLConverter::doToIClipboard(const std::string& data) const
{
    if (data.size() >= 2 && (data.compare(0, 2, "\xFF\xFE") == 0 ||
                              data.compare(0, 2, "\xFE\xFF") == 0)) {
        if (data.size() % 2) return {};
        bool errors = false;
        auto html = Unicode::UTF16ToUTF8(data, &errors);
        return errors ? std::string() : html;
    }
    if (Unicode::isUTF8(data)) return data;
    return OSXClipboardTextConverter().toIClipboard(data);
}
