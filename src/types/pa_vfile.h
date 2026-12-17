/** @file
	Parser: @b file parser type decl.

	Copyright (c) 2001-2026 Art. Lebedev Studio (https://www.artlebedev.com)
	Authors: Konstantin Morshnev <moko@design.ru>, Alexandr Petrosian <paf@design.ru>
*/

#ifndef PA_VFILE_H
#define PA_VFILE_H

#define IDENT_PA_VFILE_H "$Id: pa_vfile.h,v 1.100 2026/12/17 23:44:24 moko Exp $"

// include

#include "pa_common.h"
#include "pa_globals.h"
#include "pa_vstateless_object.h"
#include "pa_vbool.h"

// defines

#define NONAME_DAT "noname.dat"
#define VFILE_TYPE "file"

#define MODE_NAME "mode"
static const String mode_name(MODE_NAME);

// forwards

class Methoded;

/** holds received from user or read from disk file.

	@see VForm
*/
class VFile: public VStateless_object {

	const char* fvalue_ptr;
	size_t fvalue_size;
	bool ftext_tainted;
	bool fis_text_mode;
	bool fis_text_content; // false in text mode: the content as is without the BOM, line breaks are fixed in the text only
	Charset* fcharset; // charset of the bytes, if known: file::create $.charset, xdoc.file; 0 for text mode in source charset
	bool fis_charset_parameter_removed; // the charset parameter was removed from the content-type: it is added on output to any type, not to text/* only; without a known charset only a text has it
	HashStringValue ffields;

public: // Value
	
	override const char* type() const { return VFILE_TYPE; }
	override VStateless_class *get_class();

	/// VFile: true
	override bool as_bool() const { return true; }

	/// VFile: true
	override Value& as_expr_result() { return VBool::get(true); }

	/// VFile: this
	override VFile* as_vfile() { return this; }

	/// VFile: json-string
	override const String* get_json_string(Json_options& options);

	/// VFile: method,field
	override Value* get_element(const String& aname);

	/// VFile: fields
	override HashStringValue *get_hash();

public: // usage

	VFile(): fvalue_ptr(0), fvalue_size(0), ftext_tainted(false), fis_text_mode(false), fis_text_content(false), fcharset(0), fis_charset_parameter_removed(false){}

	VFile(HashStringValue& afields): fvalue_ptr(0), fvalue_size(0), ftext_tainted(false), fis_text_mode(false), fis_text_content(false), fcharset(0), fis_charset_parameter_removed(false), ffields(afields) {}

	/// WARNING: when setting text files be sure to append terminating zero to avalue_ptr
	/// WARNING: the content can be modified while creating "text" vfile
	void set(bool atainted, bool ais_text_mode, char* avalue_ptr, size_t avalue_size, const String* afile_name=0, Value* acontent_type=0, Request* r=0, Charset* acharset=0);
	void set(VFile& avfile, bool *ais_text_mode, const String* afile_name=0, Value* acontent_type=0, Request* r=0);
	void set_binary(bool atainted, const char* avalue_ptr, size_t avalue_size, const String* afile_name=0, Value* acontent_type=0, Request* r=0);
	void set_binary_text(bool atainted, const char* avalue_ptr, size_t avalue_size, const String* afile_name, Value* acontent_type, Charset& acharset);
	void set_binary_string(bool atainted, const char* avalue_ptr, size_t avalue_size);

	void save(Request_charsets& charsets, const String& file_spec, bool is_text, bool do_append=false, Charset* asked_charset=0);

	static bool is_text_mode(const String& mode);
	static bool is_valid_mode (const String& mode);

	const char* value_ptr() const { 
		if(!fvalue_ptr)
			throw Exception(PARSER_RUNTIME, 0, "getting value of stat-ed file");
		return fvalue_ptr; 
	}

	size_t value_size() const { return fvalue_size; }
	bool is_text_mode() const { return fis_text_mode; }

	HashStringValue& fields() { return ffields; }

	/// content_type is the explicit one or the one of the binary source
	Charset* detect_binary_charset(Charset* charset, Value* content_type);
	/// from 0 is the charset of the bytes, to 0 is the source one; the result remembers to_charset, also the source one
	void transcode(Charset* from_charset, Charset* to_charset);

	/// text mode bytes are in the source charset, if 0
	Charset* charset() const { return fcharset; }
	/// acharset is the charset of the bytes, always set: 0 is the source one in text mode
	void set_content_type_charset(Value* acontent_type, Charset* acharset, const String* afile_name=0, Request* r=0);
	/// the charset parameter to add on output
	Charset* output_charset(const String& content_type, Charset& text_charset);
	/// with the charset parameter of output_charset
	Value* output_content_type(Charset& text_charset);

private:
	const char* text_cstr();

	void set_all(bool atainted, bool ais_text_mode, const char* avalue_ptr, size_t avalue_size, const String* afile_name);

	void set_text_mode(bool ais_text);

	/// the charset parameter is removed if the charset of the bytes is known
	void set_content_type(Value* acontent_type, const String* afile_name=0, Request* r=0);
	Value* without_charset(Value* vcontent_type);

	void set_name(const String* afile_name);

};

#endif
