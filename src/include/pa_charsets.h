/** @file
	Parser: sql driver manager decl.

	Copyright (c) 2001-2026 Art. Lebedev Studio (https://www.artlebedev.com)
	Authors: Konstantin Morshnev <moko@design.ru>, Alexandr Petrosian <paf@design.ru>


	global sql driver manager, must be thread-safe
*/

#ifndef PA_CHARSETS_H
#define PA_CHARSETS_H

#define IDENT_PA_CHARSETS_H "$Id: pa_charsets.h,v 1.27 2026/12/26 19:54:47 moko Exp $"

#include "pa_hash.h"
#include "pa_charset.h"

#define UTF8_BOM "\xEF\xBB\xBF"
#define UTF16_BOM "\xFF\xFE" // little endian, see encodeUTF16

/// convention: use UPPERCASE keys
class Charsets: public HashString<Charset*> {
public:

	Charsets();

	Charset& get(String::Body ANAME);
	Charset& get_direct(const char *ANAME);
	Charset* get_if_exists(const char *ANAME);
	Charset& get_file_charset(String::Body ANAME);

	void load_charset(Request_charsets& charsets, String::Body ANAME, const String& afile_spec);

	// detects charset if it's not enforced, skips BOM signature if it complies charset
	static Charset* checkBOM(char *&body,size_t &body_size, Charset* enforced_charset);

	static String::C encodeUTF16(const String::C src);
};

//@{ globals
extern Charset pa_UTF8_charset;
extern Charset pa_UTF16_charset;
extern Charsets pa_charsets;
//@}

#endif
