
/** @file
	Parser: @b file parser type.

	Copyright (c) 2001-2026 Art. Lebedev Studio (https://www.artlebedev.com)
	Authors: Konstantin Morshnev <moko@design.ru>, Alexandr Petrosian <paf@design.ru>
*/

#include "classes.h"
#include "pa_base64.h"
#include "pa_vfile.h"
#include "pa_vstring.h"
#include "pa_vint.h"
#include "pa_charsets.h"
#include "pa_request.h"

volatile const char * IDENT_PA_VFILE_C="$Id: pa_vfile.C,v 1.103 2026/12/18 00:06:46 moko Exp $" IDENT_PA_VFILE_H;

// externs

extern Methoded* file_class;

// defines for statics

#define SIZE_NAME "size"
#define TEXT_NAME "text"

#define MODE_VALUE_TEXT "text"
#define MODE_VALUE_BINARY "binary"

#define CONTENT_TYPE_TEXT "text/plain"
#define CONTENT_TYPE_BINARY "application/octet-stream"

// statics

static const String size_name(SIZE_NAME);
static const String text_name(TEXT_NAME);

static const String mode_value_text(MODE_VALUE_TEXT);
static const String mode_value_binary(MODE_VALUE_BINARY);

static const String content_type_text(CONTENT_TYPE_TEXT);
static const String content_type_binary(CONTENT_TYPE_BINARY);

inline bool content_type_is_default(Value *content_type){
	if(content_type){
		const String *ct=content_type->get_string();
		return ct == &content_type_text || ct == &content_type_binary;
	}
	return true;
}

// methods

VStateless_class *VFile::get_class() { return file_class; }

HashStringValue *VFile::get_hash() { PA_UNUSED Value *prefetch=get_element(text_name); return &ffields; }


void VFile::set_all(bool atainted, bool ais_text_mode, const char* avalue_ptr, size_t avalue_size, const String* afile_name) {
	fvalue_ptr=avalue_ptr;
	fvalue_size=avalue_size;

	ftext_tainted=atainted;
	fis_text_content=ais_text_mode;
	fcharset=0;
	fis_charset_parameter_removed=false;

	ffields.clear();

	set_name(afile_name);
	ffields.put(size_name, new VDouble(fvalue_size));
	set_text_mode(ais_text_mode);
}

void VFile::set(bool atainted, bool ais_text_mode, char* avalue_ptr, size_t avalue_size, const String* afile_name, Value* acontent_type, Request* r, Charset* acharset) {
	if(ais_text_mode && avalue_ptr && avalue_size) {
		fix_line_breaks(avalue_ptr, avalue_size);
	}
	set_all(atainted, ais_text_mode, avalue_ptr, avalue_size, afile_name);
	set_content_type_charset(acontent_type, acharset, afile_name, r);
}

void VFile::set_binary(bool atainted, const char* avalue_ptr, size_t avalue_size, const String* afile_name, Value* acontent_type, Request* r) {
	set_all(atainted, false, avalue_ptr, avalue_size, afile_name);
	set_content_type(acontent_type, afile_name, r);
}

void VFile::set_binary_text(bool atainted, const char* avalue_ptr, size_t avalue_size, const String* afile_name, Value* acontent_type, Charset& acharset) {
	Charset* charset=pa_charsets.checkBOM((char*&)avalue_ptr, avalue_size, &acharset); // as ^file::create[text] from a binary, checkBOM can alter ptr, but not the content
	set_all(atainted, false /*binary content*/, avalue_ptr, avalue_size, afile_name);
	set_text_mode(true);
	set_content_type_charset(acontent_type, charset);
}

void VFile::set_binary_string(bool atainted, const char* avalue_ptr, size_t avalue_size) {
	set_all(atainted, false, avalue_ptr, avalue_size, 0);
}

void VFile::set(VFile& avfile, bool *ais_text_mode, const String* afile_name, Value* acontent_type, Request* r) {
	fvalue_ptr=avfile.fvalue_ptr;
	fvalue_size=avfile.fvalue_size;
	ftext_tainted=avfile.ftext_tainted;
	fis_text_mode=avfile.fis_text_mode;
	fis_text_content=avfile.fis_text_content;

	ffields.clear();
	for(HashStringValue::Iterator i(avfile.ffields); i; i.next())
		if(i.key() != text_name) // do not copy cached .text value
			ffields.put(*new String(i.key(), String::L_TAINTED), i.value());

	if(ais_text_mode)
		set_text_mode(*ais_text_mode);
	fcharset=avfile.fcharset;

	if(afile_name)
		set_name(afile_name);

	if(acontent_type || afile_name || ( ais_text_mode && content_type_is_default(ffields.get(content_type_name)) ))
		set_content_type(acontent_type, afile_name, r);
	else if(Value* content_type=ffields.get(content_type_name)){
		set_content_type(content_type); // the copied one
		if(fis_text_mode || fcharset) // a binary copy of a text in the source charset is output as is: the parameter with the output charset would be wrong
			fis_charset_parameter_removed|=avfile.fis_charset_parameter_removed; // removed from it already
	}
}

const char* VFile::text_cstr() {
	const char* p=value_ptr();
	size_t size=fvalue_size;
	if(fis_text_mode && fcharset){
		String::C text=Charset::transcode(String::C(p, size), *fcharset, pa_thread_request().charsets.source());
		if(fis_text_content)
			return text.str;
		p=text.str; size=text.length; // binary content, line breaks are fixed below
	} else if(fis_text_content)
		return p;

	if(const char *premature_zero_pos=(const char *)memchr(p, 0, size))
		size=premature_zero_pos-p;

	char *copy_ptr=size?pa_strdup(p, size):0;
	// text mode but binary content
	if(fis_text_mode && size)
		fix_line_breaks(copy_ptr, size);
	return copy_ptr;
}

void VFile::set_text_mode(bool ais_text_mode){
	fis_text_mode=ais_text_mode;
	if(fvalue_ptr)
		ffields.put(mode_name, new VString(ais_text_mode? mode_value_text : mode_value_binary ));
}

void VFile::set_name(const String* afile_name){
	const char *lfile_name;
	if(afile_name && !afile_name->is_empty()) {
		if(afile_name->starts_with("http://") || afile_name->starts_with("https://")){
			size_t query=afile_name->pos('?');
			if(query!=STRING_NOT_FOUND)
				afile_name=&afile_name->mid(0,query);
		}
		lfile_name=pa_filename(afile_name->taint_cstr(String::L_FILE_SPEC));
		if(!lfile_name[0])
			lfile_name=NONAME_DAT;
	} else
		lfile_name=NONAME_DAT;

	ffields.put(name_name, new VString(*new String(lfile_name, String::L_FILE_SPEC)));
}

// the position of the charset parameter with its leading ';', or 0
static const char* charset_parameter(const char* content_type) {
	for(const char* p=content_type; (p=strchr(p, ';')); p++) {
		const char* name=p+1;
		while(*name==' ' || *name=='\t')
			name++;
		if(!pa_strncasecmp(name, "charset="))
			return p;
	}
	return 0;
}

Value* VFile::without_charset(Value* vcontent_type) {
	const String* content_type=vcontent_type->get_string();
	const char* ct=content_type ? content_type->cstr() : 0;
	const char* charset=ct ? charset_parameter(ct) : 0;
	if(!charset)
		return vcontent_type;
	fis_charset_parameter_removed=true; // the removed parameter is added on output
	String& result=*new String;
	result << content_type->mid(0, charset-ct);
	if(const char* next=strchr(charset+1, ';'))
		result << content_type->mid(next-ct, content_type->length());
	return new VString(result);
}

void VFile::set_content_type(Value* acontent_type, const String* afile_name, Request* r){
	if(!acontent_type && afile_name && r)
		acontent_type=new VString(r->mime_type_of(&ffields.get(name_name)->as_string())); // the name without the URL query

	if(!acontent_type)
		acontent_type=new VString(fis_text_mode ? content_type_text : content_type_binary);

	if(!fis_text_mode) // a binary keeps a known charset of the content-type as $f.charset
		if(Charset* charset=detect_charset(acontent_type->as_string().cstr(), false /*fail_on_unknown*/))
			fcharset=charset;

	fis_charset_parameter_removed=false;
	// the charset of the bytes is known: the parameter is removed, it is added on output
	ffields.put(content_type_name, fis_text_mode || fcharset ? without_charset(acontent_type) : acontent_type);
}

void VFile::set_content_type_charset(Value* acontent_type, Charset* acharset, const String* afile_name, Request* r){
	fcharset=acharset;
	set_content_type(acontent_type, afile_name, r);
}

Charset* VFile::output_charset(const String& content_type, Charset& text_charset) {
	if(charset_parameter(content_type.cstr())) // an explicit or unknown one is kept
		return 0;
	if(fcharset) // the charset of the bytes is known: to any type
		return fcharset;
	if(fis_charset_parameter_removed || (fis_text_mode && !pa_strncasecmp(content_type.cstr(), "text/"))) // a text in the source charset is output in text_charset
		return &text_charset;
	return 0; // a binary without a known charset is output as is
}

Value* VFile::output_content_type(Charset& text_charset) {
	Value* vcontent_type=ffields.get(content_type_name);
	const String* content_type=vcontent_type ? vcontent_type->get_string() : 0;
	Charset* charset=content_type ? output_charset(*content_type, text_charset) : 0;
	if(!charset)
		return vcontent_type;

	String& result=*new String;
	result << *content_type << "; charset=" << charset->NAME_CSTR();
	return new VString(result);
}

Charset* VFile::detect_binary_charset(Charset *charset, Value* content_type){
	if(!charset && content_type)
		if(const String *ct=content_type->get_string())
			charset=detect_charset(ct->cstr());
	if(!charset)
		charset=fcharset;
	return pa_charsets.checkBOM((char*&)fvalue_ptr, fvalue_size, charset); // checkBOM can alter ptr, but not the content
}

void VFile::transcode(Charset* from_charset, Charset* to_charset){
	Charset& source_charset=pa_thread_request().charsets.source();
	String::C result=Charset::transcode(String::C(fvalue_ptr, fvalue_size), from_charset ? *from_charset : fcharset ? *fcharset : source_charset, to_charset ? *to_charset : source_charset);
	fvalue_ptr=result.str;
	fvalue_size=result.length;
	ffields.put(size_name, new VInt(fvalue_size));
	fcharset=to_charset; // an explicit one even if it is the source one: the bytes are not transcoded on output
}

void VFile::save(Request_charsets& charsets, const String& file_spec, bool is_text, bool do_append, Charset* asked_charset) {
	if(fvalue_ptr) {
		char* ptr=(char*)fvalue_ptr;
		size_t size=fvalue_size;
		Charset* charset=fcharset;
		if(is_text && asked_charset && !fis_text_content) // transcoded as on loading a text: the BOM is skipped, the file is not changed
			charset=pa_charsets.checkBOM(ptr, size, charset);
		Request_charsets bytes_charsets(charset ? *charset : charsets.source(), charsets.client(), charsets.mail()); // text mode bytes can be not in the source charset
		file_write(bytes_charsets, file_spec, ptr, size, is_text, do_append, asked_charset);
	} else
		throw Exception(PARSER_RUNTIME, &file_spec, "saving stat-ed file");
}

bool VFile::is_text_mode(const String& mode) {
	if(mode==mode_value_text)
		return true;
	if(mode==mode_value_binary)
		return false;
	throw Exception(PARSER_RUNTIME, &mode, "is an invalid mode, must be either '" MODE_VALUE_TEXT "' or '" MODE_VALUE_BINARY "'");
}

bool VFile::is_valid_mode(const String& mode) {
	return (mode==mode_value_text || mode==mode_value_binary);
}

Value* VFile::get_element(const String& aname) {
	Value* result;

	// $method
	if(result=VStateless_object::get_element(aname))
		return result;

	// $field
	if(result=ffields.get(aname))
		return result;

	// $charset - of the bytes if known, text ones without it are in the source charset
	if(aname == CHARSET_NAME) {
		Charset* charset=fis_text_mode && !fcharset ? &pa_thread_request().charsets.source() : fcharset;
		return charset ? new VString(charset->NAME()) : 0;
	}

	// $text - if not cached
	if(aname == text_name && fvalue_ptr && fvalue_size) {
		// assigned file have ptr and we really have some bytes

		result=new VString(*new String(text_cstr(), ftext_tainted ? String::L_TAINTED : String::L_AS_IS));

		// cache it
		ffields.put(text_name, result);

		return result;
	}

	return 0;
}

// the user handlers are in json.C
const String& value_json_string(String::Body key, Value& v, Json_options& options);

const String* VFile::get_json_string(Json_options& options){
	String& result=*new String("{\n", String::L_AS_IS);
	
	String * indent=NULL;

	if (options.indent){
		indent = new String(",\n\t", String::L_AS_IS); *indent << options.indent << "\"";
		result << "\t" << options.indent;
	}

	result << "\"class\":\"file\"";

	for(HashStringValue::Iterator i(ffields); i; i.next() ){
		String::Body key=i.key();
		if(key != text_name){
			Value* value=i.value();
			if(key == content_type_name && (fcharset || fis_charset_parameter_removed)) // for restoring, as before the parameter was removed
				value=output_content_type(pa_thread_request().charsets.source());
			indent ? result << *indent : result << ",\n\"";
			result << String(key, String::L_JSON) << "\":" << value_json_string(key, *value, options);
		}
	}

	if(fvalue_ptr){
		switch(options.file){
			case Json_options::F_BASE64:
				{
					indent ? result << *indent : result << ",\n\"";
					result << "base64\":\"";
					const char* encoded=pa_base64_encode(fvalue_ptr, fvalue_size);
					result.append_help_length(encoded, 0, String::L_JSON);
					result << "\"";
					break;
				}
			case Json_options::F_TEXT:
				{
					indent ? result << *indent : result << ",\n\"";
					result << "text\":\"";
					result.append_help_length(text_cstr(), 0, String::L_JSON);
					result << "\"";
					break;
				}
			case Json_options::F_BODYLESS: break;
		}
	}

	result << "\n" << options.indent << "}";
	return &result;
}
