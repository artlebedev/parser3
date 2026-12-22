/**	@file
	Parser: @b mail class.
	relies on gmime library, by Jeffrey Stedfast <fejj@helixcode.com>

	Copyright (c) 2001-2026 Art. Lebedev Studio (https://www.artlebedev.com)
	Authors: Konstantin Morshnev <moko@design.ru>, Alexandr Petrosian <paf@design.ru>
*/

#include "pa_sapi.h"
#include "pa_vmail.h"
#include "pa_vstring.h"
#include "pa_request.h"
#include "pa_common.h"
#include "pa_base64.h"
#include "pa_charset.h"
#include "pa_charsets.h"
#include "pa_random.h"
#include "pa_vdate.h"
#include "pa_vfile.h"
#include "pa_varray.h"
#include "pa_uue.h"
#include "pa_threads.h"

volatile const char * IDENT_PA_VMAIL_C="$Id: pa_vmail.C,v 1.169 2026/12/22 15:14:08 moko Exp $" IDENT_PA_VMAIL_H;

#ifdef WITH_MAILRECEIVE
extern "C" {
#include "gmime/gmime.h"
}

#include "pa_charsets.h"
#endif

// defines

#define RAW_NAME "raw"
#define ELEMENTS_NAME "elements"

// internals

enum PartType {
	P_TEXT,
	P_HTML,
	P_FILE,
	P_MESSAGE,
	P_TYPES_COUNT
};

static const char* const part_name_begins[P_TYPES_COUNT] = {
	"text",
	"html",
	"file",
	"message"
};

// defines for statics

#define FORMAT_NAME "format"
#define CHARSET_NAME "charset"
#define CID_NAME "content-id"

#define CONTENT_TRANSFER_ENCODING_NAME "content-transfer-encoding"
#define CONTENT_TRANSFER_ENCODING_CAPITALIZED "Content-Transfer-Encoding"

// statics

static const String format_name(FORMAT_NAME);
static const String charset_name(CHARSET_NAME);


// VMail

extern Methoded* mail_class;

VMail::VMail(): VStateless_class(mail_class) {}

#ifdef WITH_MAILRECEIVE

#define EXCEPTION_VALUE "x-exception"

#if GMIME_MAJOR_VERSION > 2
#define GMIME3_TRANSCODE(value) transcode(value)
#else
#define GMIME3_TRANSCODE(value) (value)
#endif

static THREAD_LOCAL Charset* source_charset;

/// releases the reference to the object [stream, filter, parser, message] when the scope is left
class Temp_gobject_ref {
	gpointer fobject;
public:
	Temp_gobject_ref(gpointer aobject): fobject(aobject) {}
	~Temp_gobject_ref() { g_object_unref(fobject); }
};

/// the stream keeps the filter, so the reference of the caller is released
static void add_filter(GMimeStream *stream, GMimeFilter *filter) {
	if(filter) {
		g_mime_stream_filter_add(GMIME_STREAM_FILTER(stream), filter);
		g_object_unref(filter);
	}
}

static const char *transcode(const char *value) {
	if(value && !source_charset->isUTF8()){
		String::C transcoded=Charset::transcode(String::C(value, strlen(value)), pa_UTF8_charset, *source_charset);
		value=transcoded.str;
	}
	return value;
}

static void putReceived(HashStringValue& received, const char* name, Value* value, bool capitalizeName=false) {
	if(name && value)
		received.put(capitalizeName ? capitalize(pa_strdup(name)) : pa_strdup(name), value);
}

static void putReceived(HashStringValue& received, const char* name, const char* value, bool capitalizeName=false) {
	if(name && value)
		putReceived(received, name, new VString(pa_strdup(value)), capitalizeName);
}

static void putReceived(HashStringValue& received, const char* name, time_t value) {
	if(name)
		received.put(pa_strdup(name), new VDate(value) );
}

struct Field2received_info {
	HashStringValue *hash;
	HashStringValue *elements;

	Field2received_info(HashStringValue& part){
		VHash* vhash(new VHash);
		VHash* velements(new VHash);
		putReceived(part, RAW_NAME, vhash);
		putReceived(part, ELEMENTS_NAME, velements);
		hash=&vhash->hash();
		elements=&velements->hash();
	}
};


static void MimeHeaderField2received(const char* name, const char* value, gpointer data) {
	Field2received_info* info=static_cast<Field2received_info*>(data);

	if(name && value){
		name = capitalize(pa_strdup(name));
		VString *svalue = new VString(pa_strdup(GMIME3_TRANSCODE(value)));

		info->hash->put(name, svalue);

		// elements
		VArray* varray=(VArray*)(info->elements->get(name));
		if(!varray)
			info->elements->put(name, varray=new VArray());
		varray->array()+=svalue;
	}
}

static void parse(Request& r, GMimeMessage *message, HashStringValue& received);

#ifndef DOXYGEN
struct MimePart2body_info {
	Request* r;
	HashStringValue* body;
	int partCounts[P_TYPES_COUNT];
};
#endif

#if GMIME_MAJOR_VERSION > 2
typedef void (* GMimeHeaderForeachFunc) (const char *name, const char *value, gpointer user_data);

void g_mime_header_list_foreach (GMimeHeaderList *headers, GMimeHeaderForeachFunc func, gpointer user_data) {
	int cnt = g_mime_header_list_get_count(headers);
	for(int i = 0; i < cnt; i++){
		GMimeHeader *header = g_mime_header_list_get_header_at(headers, i);
		func (g_mime_header_get_name(header), g_mime_header_get_value(header), user_data);
	}
}

#define g_mime_part_get_content_object(arg) g_mime_part_get_content(arg)
#define g_mime_filter_crlf_new(encode, dots) g_mime_filter_dos2unix_new(encode)

#define G_MIME_CTYPE_PARAMS(action) {							\
	GMimeParamList *params=g_mime_content_type_get_parameters(type);		\
	int cnt = g_mime_param_list_length(params);					\
	for(int i = 0; i < cnt; i++){							\
		GMimeParam *param = g_mime_param_list_get_parameter_at(params, i);	\
		action									\
	}}

#else

#define G_MIME_CTYPE_PARAMS(action) {							\
	const GMimeParam *param=g_mime_content_type_get_params(type);			\
	while(param) {									\
		action									\
		param=g_mime_param_next(param);						\
	}}

#define g_mime_init() g_mime_init(0)

#define g_mime_parser_construct_message(msg,p) g_mime_parser_construct_message(msg)

#endif

static char *readStream(GMimeStream* gstream, size_t &length){
	length=MAX_STRING;
	char *result=(char*)pa_malloc_atomic(length+1);
	char *ptr=result;

	while(true) {
		size_t current_size=ptr-result;
		ssize_t todo_size=length-current_size;
		ssize_t received_size=g_mime_stream_read (gstream, ptr, todo_size);

		if(received_size<0)
			throw Exception(PARSER_RUNTIME, 0, "mail content stream read error");
		if(received_size==0)
			break;
		if(received_size==todo_size) {
			length=length*2;
			result=(char *)pa_realloc(result, length+1);
			ptr=result+current_size+received_size;
		} else {
			ptr+=received_size;
		}
	}

	length=ptr-result;
	result[length]='\0';
	return result;
}

static void MimePart2body(GMimeObject *parent, GMimeObject *part, gpointer data) {
	MimePart2body_info& info=*static_cast<MimePart2body_info *>(data);

	// skipping message/partial & frames
	if (GMIME_IS_MESSAGE_PARTIAL (part) || GMIME_IS_MULTIPART (part))
		return;
	
	if (GMimeContentType *type=g_mime_object_get_content_type(part)) {
		PartType partType=P_FILE;
		
		if (GMIME_IS_MESSAGE_PART(part)){
			partType=P_MESSAGE;
		} else {
			const char *disposition=g_mime_object_get_disposition(part);
			if(!disposition || strcasecmp(disposition, GMIME_DISPOSITION_ATTACHMENT)){
				if(g_mime_content_type_is_type(type, "text", "plain"))
					partType=P_TEXT;
				else if(g_mime_content_type_is_type(type, "text", "html"))
					partType=P_HTML;
			}
		}

		// partName
		int partNumber=++info.partCounts[partType];
		const char *partName=part_name_begins[partType];
		
		char partNameNumbered[MAX_STRING];
		pa_snprintf(partNameNumbered, MAX_STRING, "%s%d", partName, partNumber);

		// $.partN[
		VHash* vpartHash(new VHash);
		if(partNumber==1)
			putReceived(*info.body, partName, vpartHash);
		putReceived(*info.body, partNameNumbered, vpartHash);

		HashStringValue& partHash=vpartHash->hash();

		// $.raw[
		Field2received_info f2r_info(partHash);
		g_mime_header_list_foreach(part->headers, MimeHeaderField2received, &f2r_info);

		// $.content-type[
		VHash* vcontent_type(new VHash);
		putReceived(partHash, "content-type", vcontent_type);

		// $.value[text/plain]
		char value[MAX_STRING];
		pa_snprintf(value, MAX_STRING, "%s/%s", type->type ? type->type : "x-unknown", type->subtype ? type->subtype : "x-unknown");
		putReceived(vcontent_type->hash(), VALUE_NAME, value);

		// $.charset[windows-1251] && co
		G_MIME_CTYPE_PARAMS(
			putReceived(vcontent_type->hash(), g_mime_param_get_name(param), transcode(g_mime_param_get_value(param)), true /*capitalizeName*/);
		);

		if (GMIME_IS_MESSAGE_PART (part)) {
			/* message/rfc822, $.raw[] will be overwitten */
			GMimeMessage *message = g_mime_message_part_get_message ((GMimeMessagePart *) part);
			parse(*info.r, message, partHash);
		} else {
			GMimePart *gpart = (GMimePart *)part;

			putReceived(partHash, "description", GMIME3_TRANSCODE(g_mime_part_get_content_description(gpart)));
			putReceived(partHash, "content-id", g_mime_part_get_content_id(gpart));
			putReceived(partHash, "content-md5", g_mime_part_get_content_md5(gpart));
			putReceived(partHash, "content-location", g_mime_part_get_content_location(gpart));

			// $.value[string|file]
			if(GMimeDataWrapper* gcontent=g_mime_part_get_content_object(gpart)){
				GMimeStream* gstream=g_mime_stream_filter_new(g_mime_data_wrapper_get_stream(gcontent));
				Temp_gobject_ref gstream_ref(gstream);
				
				add_filter(gstream, g_mime_filter_basic_new(g_mime_part_get_content_encoding(gpart), false));
				
				size_t length;
				
				if(partType==P_FILE) {
					char *content=readStream(gstream, length);
					const char* content_filename=transcode(g_mime_part_get_filename(gpart));
					Value* vfile_content_type=content_filename ? new VString(info.r->mime_type_of(content_filename)) : 0;
					// a text in a known charset, the bytes are as is
					Value *vcharset=vcontent_type->hash().get("Charset");
					Charset* charset=vcharset ? pa_charsets.get_if_exists(vcharset->as_string().cstr()) : 0;
					VFile* vfile(new VFile);
					if(charset)
						vfile->set_binary_text(true /*tainted*/, content, length, new String(content_filename), vfile_content_type, *charset);
					else
						vfile->set_binary(true /*tainted*/, content, length, new String(content_filename), vfile_content_type);
					putReceived(partHash, VALUE_NAME, vfile);
				} else {
					// P_TEXT, P_HTML
					add_filter(gstream, g_mime_filter_crlf_new(false, false));
					bool to_utf8=false;
					if(Value *charset=vcontent_type->hash().get("Charset"))
						if(GMimeFilter* filter=g_mime_filter_charset_new(charset->get_string()->cstr(), "UTF-8")){ // to the source one as the headers: iconv loses the chars absent there
							add_filter(gstream, filter);
							to_utf8=true;
						}
					
					char *content=readStream(gstream, length);
					putReceived(partHash, VALUE_NAME, new VString(to_utf8 ? transcode(content) : content)); // tainted, as headers
				}
			}
		}
	}
}

static void parse(Request& r, GMimeMessage *message, HashStringValue& received) {
	try {
		// firstly user-defined strings go
		//  user headers
		{
			// $.raw[
			Field2received_info f2r_info(received);
			g_mime_header_list_foreach(g_mime_object_get_header_list(GMIME_OBJECT(message)), MimeHeaderField2received, &f2r_info);
		}

		//  secondly standard headers
		putReceived(received, "message-id", g_mime_message_get_message_id(message));

#if GMIME_MAJOR_VERSION > 2
		const char *msg_from=internet_address_list_to_string(g_mime_message_get_addresses (message, GMIME_ADDRESS_TYPE_FROM), NULL, false);
		const char *msg_to=internet_address_list_to_string(g_mime_message_get_addresses (message, GMIME_ADDRESS_TYPE_TO), NULL, false);
		const char *msg_cc=internet_address_list_to_string(g_mime_message_get_addresses (message, GMIME_ADDRESS_TYPE_CC), NULL, false);
		const char *msg_reply_to=internet_address_list_to_string(g_mime_message_get_addresses (message, GMIME_ADDRESS_TYPE_REPLY_TO), NULL, false);

		GDateTime *gdate = g_mime_message_get_date(message);
		time_t date = gdate ? g_date_time_to_unix(gdate) : 0;
#else
		const char *msg_from=g_mime_message_get_sender(message);
		const char *msg_to=internet_address_list_to_string(g_mime_message_get_recipients(message, GMIME_RECIPIENT_TYPE_TO), false);
		const char *msg_cc=internet_address_list_to_string(g_mime_message_get_recipients(message, GMIME_RECIPIENT_TYPE_CC), false);
		const char *msg_reply_to=g_mime_message_get_reply_to(message);

		time_t date;
		g_mime_message_get_date(message, &date, 0);
#endif
		putReceived(received, "from", transcode(msg_from));
		putReceived(received, "to", transcode(msg_to));
		putReceived(received, "cc", transcode(msg_cc));
		putReceived(received, "reply-to", transcode(msg_reply_to));
		putReceived(received, "subject", transcode(g_mime_message_get_subject(message)));

		// allocated for the caller, putReceived has made the copies
#if GMIME_MAJOR_VERSION > 2
		g_free((void *)msg_from);
		g_free((void *)msg_reply_to);
#endif
		g_free((void *)msg_to);
		g_free((void *)msg_cc);

		// .date(time_t in UTC)
		putReceived(received, "date", date);

		// .body[part/parts
		MimePart2body_info info={&r, &received, {0}};
		g_mime_message_foreach(message, MimePart2body, &info);

	} catch(const Exception& e) {
		putReceived(received, VALUE_NAME, "<exception occurred while parsing message>");
		putReceived(received, EXCEPTION_VALUE, e.comment());
	} catch(...) {
		putReceived(received, VALUE_NAME, "<exception occurred while parsing message>");
	}
}

/// must be called before any gmime object is created
static void gmime_init() {
	SYNCHRONIZED; // the first initialization is not thread safe, the next ones do nothing. Never shut down: the next message needs it
	g_mime_init();
}

/// the message of the stream into the hash, the same for the incoming one and the one in memory. The reference to the @a source stays with the caller
static void parse_stream(Request& r, GMimeStream *source, HashStringValue& received) {
	source_charset=&r.charsets.source();
	GMimeParser *parser = g_mime_parser_new_with_stream(source);
	Temp_gobject_ref parser_ref(parser);
	try {
		// parse the message
		if(GMimeMessage *message=g_mime_parser_construct_message(parser, NULL)){
			Temp_gobject_ref message_ref(message);
			parse(r, message, received);
		}
	} catch(const Exception& e) {
		putReceived(received, VALUE_NAME, "<exception occurred while parsing message>");
		putReceived(received, EXCEPTION_VALUE, e.comment());
	}
}

void VMail::fill_received(Request& r) {
	if(r.request_info.mail_received) {
		gmime_init();
#if GMIME_MAJOR_VERSION > 2
		GMimeStream *source = g_mime_stream_pipe_new(STDIN_FILENO);
#else
		GMimeStream *source = g_mime_stream_fs_new(STDIN_FILENO);
#endif
		// not released: it would close stdin
		parse_stream(r, source, vreceived.hash());
	}
}

VHash& VMail::parse_message(Request& r, const char* message, size_t length) {
	VHash& result=*new VHash;
	gmime_init();
	GMimeStream *source = g_mime_stream_mem_new_with_buffer(message, length);
	Temp_gobject_ref source_ref(source);
	parse_stream(r, source, result.hash());
	return result;
}

#else // WITH_MAILRECEIVE
void VMail::fill_received(Request&){}
#endif // WITH_MAILRECEIVE

typedef int (*string_contains_char_which_check)(int);

static bool string_contains_char_which(const char* string, string_contains_char_which_check check) {
	while(char c=*string++) {
		if(check((unsigned char)c))
			return true;
	}
	return false;
}

static char *trimBoth(char *s) {
	// sanity check
	if(!s)
		return 0;

	// trim head whitespace
	while(*s && isspace((unsigned char)*s))
		s++;
	// trim tail whitespace
	char *tail=s+strlen(s);
	if(tail>s) {
		do {
			--tail;
			if(isspace((unsigned char)*tail))
				*tail=0;
			else
				break; // the spaces inside are kept
		} while(tail>s);
	}
	// return it
	return s;
}

static int is_8bit(int c) {
	return c & 0x80;
}

/// address: domain is converted with idna, local part is UTF-8 [RFC 6532, SMTPUTF8 is up to MTA]
static const char *extractEmail(char *email, Charset& charset) {
	email=trimBoth(email);

	/*
		http://www.faqs.org/rfcs/rfc822.html

		addr-spec   =  local-part "@" domain        ; global address
	
		local-part  =  word *("." word)             ; uninterpreted case-preserved
		word        =  atom / quoted-string

		domain      =  sub-domain *("." sub-domain)
		sub-domain  =  domain-ref / domain-literal
		domain-ref  =  atom                         ; symbolic reference

		domain-literal << ignoring for now
		quoted-string in word << ignoring for now

		atom        =  1*<any CHAR except specials, SPACE and CTLs>  << the ONLY to check

		specials    =  "(" / ")" / "<" / ">" / "@"  ; Must be in quoted-
				/  "," / ";" / ":" / "\" / <">  ;  string, to use
				/  "." / "[" / "]"              ;  within a word.

	*/
	const char* exception_type="email.format";
	const String& source=*new String(email, String::L_TAINTED);
	if(strpbrk(email, "()<>,;:\\\"[]"/*specials minus @ and . */))
		throw Exception(exception_type, &source, "email contains bad characters (specials)");
	if(string_contains_char_which(email, (string_contains_char_which_check)isspace))
		throw Exception(exception_type, &source, "email contains bad characters (whitespace)");
	if(string_contains_char_which(email, (string_contains_char_which_check)iscntrl))
		throw Exception(exception_type, &source, "email contains bad characters (control)");
	if(!*email)
		throw Exception(exception_type, 0, "email is empty");

	char *domain=rsplit(email, '@');
	if(string_contains_char_which(email, is_8bit) && !charset.isUTF8())
		email=(char *)Charset::transcode(String::C(email, strlen(email)), charset, pa_UTF8_charset).str;
	return domain ? pa_strcat(email, "@", pa_idna_encode(domain, charset)) : email;
}

/// skips "quoted string", (comment) or <address>, returns the closing char or the terminating zero
static char *skip_enclosed(char *s) {
	if(*s=='<') // address
		return s+strcspn(s, ">");

	if(*s=='"') { // quoted string
		for(s++; *s && *s!='"'; s++)
			if(*s=='\\' && s[1])
				s++; // quoted-pair
		return s;
	}

	// comment, can be nested
	int depth=1;
	for(s++; *s; s++)
		if(*s=='\\' && s[1])
			s++; // quoted-pair
		else if(*s=='(')
			depth++;
		else if(*s==')' && --depth==0)
			break;
	return s;
}

/// returns the first of the chars outside "quoted strings", (comments) and <addresses> or the terminating zero
static char *mail_find(char *s, const char *chars) {
	for(; *s && !strchr(chars, *s); s++)
		if(*s=='"' || *s=='(' || *s=='<') {
			s=skip_enclosed(s);
			if(!*s)
				break;
		}
	return s;
}

/// display name or comment: kept if ascii, otherwise encoded without quotes [an encoded-word can't be in a quoted-string]
static const char *mail_display_text(char *text, Charset& charset) {
	text=trimBoth(text);
	if(!string_contains_char_which(text, is_8bit))
		return text;

	char *unquoted=text; // in place, it is not longer
	bool quoted=false;
	for(const char *s=text; *s; s++) {
		if(*s=='"') {
			quoted=!quoted;
			continue;
		}
		if(*s=='\\' && quoted && s[1])
			s++; // quoted-pair
		*unquoted++=*s;
	}
	return pa_mail_header_encode(String::C(text, unquoted-text), charset, 0, MAIL_HEADER_WHOLE);
}

/// [display name] <address> [(comment)] or address [(comment)], the address is appended to envelope if it is given
static const char *mail_mailbox(char *item, Charset& charset, String* envelope) {
	const char *name=0; // 0: no angle brackets
	char *address=item;
	char *after_address=item; // where the comment is searched
	char *angle=mail_find(item, "<");
	if(*angle) {
		char *close=skip_enclosed(angle);
		after_address= *close ? close+1 : close;
		*angle=0;
		*close=0;
		name=mail_display_text(item, charset);
		address=angle+1;
	}

	const char *comment=0;
	for(char *paren; *(paren=mail_find(after_address, "("));) {
		char *close=skip_enclosed(paren);
		char *rest= *close ? close+1 : close;
		if(!rest[strspn(rest, " \t\r\n")]) { // the last one is kept as the comment
			*close=0;
			*paren=0; // ends the address without angle brackets
			comment=mail_display_text(paren+1, charset);
			break;
		}
		memmove(paren, rest, strlen(rest)+1); // others are cut out
	}
	if(name && after_address[strspn(after_address, " \t\r\n")])
		throw Exception("email.format", new String(after_address, String::L_TAINTED), "text after <address>, missing comma?");

	const char *email=extractEmail(address, charset);
	if(envelope) {
		if(!envelope->is_empty())
			*envelope << ",";
		envelope->append_help_length(email, 0, String::L_TAINTED);
	}

	String::Body result;
	if(name) {
		if(*name)
			result << name << " ";
		result << "<" << email << ">";
	} else
		result << email;
	if(comment)
		result << " (" << comment << ")";
	return result.cstr();
}

/// the header text with the length of its last line
class Mail_header_line {
	String::Body result;
	size_t column; // where the last line ends
public:
	Mail_header_line(size_t acolumn): column(acolumn){}

	Mail_header_line& operator<<(const char *s){
		result << s;
		column+=strlen(s);
		return *this;
	}

	void add(char separator, const char *text){
		if(separator==',')
			*this << ",";
		if(separator){
			if(column+1+strlen(text)>MAIL_HEADER_LINE_SOFT_LIMIT){
				result << "\n";
				column=0;
			}
			*this << " ";
		}
		*this << text;
	}

	const char *cstr(){ return result.cstr(); }
};

/**
	address list header, RFC 5322: [display name] <address> [(comment)], address [(comment)], group: address, ...;
	display names and comments with 8-bit chars are encoded, ';' outside a group separates as ','.
	the lines are folded between the addresses, the addresses are appended to envelope if it is given
*/
static const char *mail_address_list(String::C text, Charset& charset, size_t column, String* envelope) {
	char *list=pa_mail_header_strdup(text);
	Mail_header_line result(column);
	char separator=0; // nothing before the first item
	for(char *s=list; ; s++) {
		char *item=s;
		s=mail_find(s, ",;:");
		char delimiter=*s;
		*s=0;
		item=trimBoth(item);

		if(delimiter==':') { // group: name: address, ...;
			result.add(separator, pa_strcat(mail_display_text(item, charset), ":"));
			separator=' '; // after the group name
			do {
				item=++s;
				s=mail_find(s, ",;");
				delimiter=*s;
				*s=0;
				item=trimBoth(item);
				if(*item) {
					result.add(separator, mail_mailbox(item, charset, envelope));
					separator=',';
				}
			} while(delimiter==',');
			if(delimiter==';') // an unclosed group is kept unclosed
				result << ";";
			separator=',';
		} else if(*item) {
			result.add(separator, mail_mailbox(item, charset, envelope));
			separator=',';
		}

		if(!delimiter)
			break;
	}

	return result.cstr();
}

static bool is_address_header(const String& low_name) {
	static const char* const names[]={"from", "sender", "reply-to", "to", "cc", "bcc", "disposition-notification-to", 0};
	for(const char* const* name=names; *name; name++)
		if(low_name==*name)
			return true;
	return false;
}

#ifndef DOXYGEN
struct Store_message_element_info {
	Request_charsets& charsets;
	String& header;
	const String* & from;
	bool extract_to; String* & to;
	bool mime_version_specified;
	Array<Value*>* parts[P_TYPES_COUNT];
	int parts_count;
	Value* body; // of the old form, becomes the text part
	bool content_type_deferred; // not written as a header, the caller uses it
	Value* content_type;
	bool had_content_disposition;
	bool had_content_transfer_encoding;

	Store_message_element_info(Request_charsets& acharsets, String& aheader, const String* & afrom, bool aextract_to, String* & ato):
		charsets(acharsets),
		header(aheader),
		from(afrom),
		extract_to(aextract_to), to(ato),
		mime_version_specified(false),
		parts_count(0),
		body(0), content_type_deferred(false), content_type(0),
		had_content_disposition(false),
		had_content_transfer_encoding(false)
	{
		for(int pt=0; pt<P_TYPES_COUNT; pt++)
			parts[pt]=new Array<Value*>(1);
	}
};
#endif

static void store_message_element(HashStringValue::key_type raw_element_name, HashStringValue::value_type element_value, Store_message_element_info *info) {
	const String& low_element_name=String(raw_element_name, String::L_TAINTED).change_case(info->charsets.source(), String::CC_LOWER);

	if(info->body && raw_element_name=="body")
		return; // becomes the text part

	// exclude internals
	if(low_element_name==MAIL_OPTIONS_NAME
		|| low_element_name==CHARSET_NAME
		|| low_element_name==VALUE_NAME
		|| low_element_name==RAW_NAME
		|| low_element_name==ELEMENTS_NAME
		|| low_element_name==FORMAT_NAME
		|| low_element_name==NAME_NAME
		|| low_element_name==CID_NAME
		|| low_element_name==MAIL_DEBUG_NAME)
		return;

	// grep parts
	for(int pt=0; pt<P_TYPES_COUNT; pt++) {
		if(low_element_name.starts_with(part_name_begins[pt])) {
			// check that $.message# '#' is digit
			size_t start_len=strlen(part_name_begins[pt]);
			if(low_element_name.length()>start_len) {
				const char* at_num=low_element_name.mid(start_len, start_len+1).cstr();
				if(!isdigit((unsigned char)*at_num))
					continue;
			}
			*info->parts[pt]+=element_value;
			info->parts_count++;
			return;
		}
	}

	// fetch some special headers
	if(low_element_name==CONTENT_DISPOSITION)
		info->had_content_disposition=true;
	if(low_element_name==CONTENT_TRANSFER_ENCODING_NAME)
		info->had_content_transfer_encoding=true;
	if(low_element_name=="mime-version")
		info->mime_version_specified=true;

	// has content type?
	if(low_element_name==CONTENT_TYPE_NAME) {
		info->content_type=element_value;
		if(info->content_type_deferred)
			return;
	}

	// preparing header line
	const String& source_line=attributed_meaning_to_string(*element_value, String::L_AS_IS);

	if(source_line.is_empty())
		return; // we don't need empty headers here [used in clearing content-disposition]

	const char* source_line_cstr=source_line.cstr();
	String::C mail=Charset::transcode(String::C(source_line_cstr, source_line.length()), info->charsets.source(), info->charsets.mail());

	size_t column=raw_element_name.length()+2; // after "Name: "
	const char* mail_line;

	if(is_address_header(low_element_name)) {
		String* envelope=0; // addresses for sendmail -f and SMTP RCPT
		if(low_element_name=="from")
			info->from=envelope=new String;
		bool is_bcc=low_element_name=="bcc";
		if(info->extract_to && (low_element_name=="to" || low_element_name=="cc" || is_bcc)) { // defined only when SMTP used, see mail.C [collecting info for RCPT to-s]
			if(!info->to)
				info->to=new String;
			envelope=info->to;
		}
		mail_line=mail_address_list(String::C(source_line_cstr, source_line.length()), info->charsets.source(), column, envelope); // before transcoding: its &#NNN; would be split at ;
		if(info->extract_to && is_bcc) // blinding it
			return;
	} else
		mail_line=pa_mail_header_encode(mail, info->charsets.mail(), column, MAIL_HEADER_FOLD);

	// append header line
	info->header << capitalize(raw_element_name.cstr()) << ": " << mail_line << "\n";
}

/// headers are found in any case, unlike options
static Value* get_header(HashStringValue& hash, const char* name) {
	for(HashStringValue::Iterator i(hash); i; i.next())
		if(strcasecmp(i.key().cstr(), name)==0)
			return i.value();
	return 0;
}

static const String& file_value_to_string(Request& r, Value* send_value) {
	String& result=*new String;

	VFile* vfile;
	const String* file_name=0;
	Value* vformat=0;
	Value* vcid=0;
	const String* dummy_from;
	String* dummy_to;
	Store_message_element_info info(r.charsets, result, dummy_from, false, dummy_to);

	HashStringValue *send_hash=send_value->get_hash();
	if(send_hash && !dynamic_cast<VFile*>(send_value)) { // hash
		info.content_type_deferred=true; // written below, with the file name
		send_hash->for_each<Store_message_element_info*>(store_message_element, &info);

		// $.value
		if(Value* value=send_hash->get(value_name))
			vfile=value->as_vfile();
		else
			throw Exception(PARSER_RUNTIME, 0, "file part has no $value");

		// $.format
		vformat=send_hash->get(format_name);

		// $.content-id
		vcid=get_header(*send_hash, CID_NAME);

		// $.name
		if(Value* vfile_name=send_hash->get(name_name)) // $name specified 
			file_name=&vfile_name->as_string();
	} else  // must be VFile then
		vfile=send_value->as_vfile();

	if(!file_name)
		file_name=&vfile->fields().get(name_name)->as_string();

	const char* file_name_cstr;
	const char* quoted_file_name_cstr;
	{
		Request_charsets charsets(r.charsets.source(), r.charsets.mail()/*uri!*/, r.charsets.mail());
		file_name_cstr=file_name->untaint_and_transcode_cstr(String::L_FILE_SPEC, &charsets);
		quoted_file_name_cstr=pa_mail_header_encode(String::C(file_name_cstr, strlen(file_name_cstr)), r.charsets.mail(), 0, MAIL_HEADER_WHOLE /* in quotes, not folded */);
	}

	// Content-Type: application/octet-stream, or $.content-type
	const String* content_type=info.content_type ? &attributed_meaning_to_string(*info.content_type, String::L_AS_IS) : 0;
	if(!content_type || content_type->is_empty())
		content_type=&r.mime_type_of(file_name_cstr);
	if(Charset* charset=vfile->output_charset(*content_type, r.charsets.source())) // as on output, the bytes are sent as is
		content_type=&(*new String << *content_type << "; charset=" << charset->NAME_CSTR());
	result
		<< HTTP_CONTENT_TYPE_CAPITALIZED ": "
		<< content_type->cstr()
		<< "; name=\""
		<< quoted_file_name_cstr
		<< "\"\n";

	if(!info.had_content_disposition) // $.Content-Disposition wasn't specified by user
		result
			<< CONTENT_DISPOSITION_CAPITALIZED ": "
			<< ( vcid ? CONTENT_DISPOSITION_INLINE : CONTENT_DISPOSITION_ATTACHMENT )
			<< "; "
			<< CONTENT_DISPOSITION_FILENAME_NAME"=\"" << quoted_file_name_cstr << "\"\n";

	if(vcid)
		result
			<< "Content-Id: <"
			<< vcid->as_string()
			<< ">\n"; // @todo: value must be escaped as %hh

	const String* type=vformat?&vformat->as_string():0;
	if(!type/*default*/ || *type=="base64") {
		result << CONTENT_TRANSFER_ENCODING_CAPITALIZED ": base64\n\n";
		result << pa_base64_encode(vfile->value_ptr(), vfile->value_size());
	} else {
		if(*type=="uue") {
			result << CONTENT_TRANSFER_ENCODING_CAPITALIZED ": x-uuencode\n\n";
			result << pa_uuencode((const unsigned char*)vfile->value_ptr(), vfile->value_size(), file_name_cstr);
		} else
			throw Exception(PARSER_RUNTIME, type, "unknown attachment encode format");
	}

	return result;
}

static const String& text_value_to_string(Request& r, PartType pt, Value* send_value, Store_message_element_info& info) {
	String& result=*new String;

	Value* text_value;
	if(HashStringValue* send_hash=send_value->get_hash()) {
		// $.USER-HEADERS
		info.body=0; // reset
		info.content_type_deferred=false;
		send_hash->for_each<Store_message_element_info*>(store_message_element, &info);
		// $.value
		text_value=send_hash->get(value_name);
		if(!text_value)
			throw Exception(PARSER_RUNTIME, 0, "%s part has no $" VALUE_NAME, part_name_begins[pt]);
	} else
		text_value=send_value;

	if(!info.content_type) {
		result 
			<< HTTP_CONTENT_TYPE_CAPITALIZED ": text/" << (pt==P_TEXT?"plain":"html")
			<< "; charset=" << info.charsets.mail().NAME()
			<< "\n";
	}
	if(!info.had_content_transfer_encoding)
		result << CONTENT_TRANSFER_ENCODING_CAPITALIZED << ": 8bit\n";

	// header|body separator
	result << "\n"; 

	// body
	const String* body;
	String::Language body_lang=String::L_AS_IS;

	switch(pt) {
	case P_TEXT:
		{
			body=&text_value->as_string();
			break;
		}
	case P_HTML:
		{
			body_lang=String::Language(String::L_HTML | String::L_OPTIMIZE_BIT);
			if(text_value->get_junction())
				body=&r.process_to_string(*text_value);
			else
				throw Exception(PARSER_RUNTIME, 0, "html part value must be code");
			break;
		}
	default:
		throw Exception(0, 0, "unhandled part type #%d", pt);
	}

	if(body) {
		Request_charsets charsets(r.charsets.source(), r.charsets.mail()/*uri!*/, r.charsets.mail());
		const char* body_cstr=body->untaint_and_transcode_cstr(body_lang, &charsets);
		result.append_know_length(body_cstr, strlen(body_cstr), String::L_CLEAN);
	}

	return result;
}

/// @todo files and messages in order (file, file2, ...)
const String& VMail::message_hash_to_string(Request& r, HashStringValue* message_hash, const String* & from, bool extract_to, String* & to) {
	
	if(!message_hash)
		throw Exception(PARSER_RUNTIME, 0, "message must be hash");

	String& result=*new String;

	if(Value* vrecodecharset_name=message_hash->get(charset_name))
		r.charsets.set_mail(pa_charsets.get(vrecodecharset_name->as_string()));
	else
		r.charsets.set_mail(r.charsets.source());
	// no big deal that we leave it set. they wont miss this point which would reset it

	Store_message_element_info info(r.charsets, result, from, extract_to, to);

	{
		// for backward compatibilyty $.body+$.content-type -> $.text[$.value[] $.content-type[]]

		Value* body=message_hash->get("body");
		if(body) {
			info.body=body; // skipped in store_message_element, the hash is not changed
			info.content_type_deferred=true; // goes to the text part
		}
		message_hash->for_each<Store_message_element_info*>(store_message_element, &info);

		if(body) {
			VHash& text_part=*new VHash(); 
			HashStringValue& hash=text_part.hash();
			hash.put(value_name, body);
			if(info.content_type)
				hash.put(content_type_name, info.content_type);
			
			*info.parts[P_TEXT]+=&text_part;
			info.parts_count++;
		}

		if(!info.mime_version_specified)
			result << "MIME-Version: 1.0\n"; // MIME-Version: default
	}

	int textCount=info.parts[P_TEXT]->count();
	if(textCount>1)
		throw Exception(PARSER_RUNTIME, 0, "multiple text parts are not supported, use file part");
	int htmlCount=info.parts[P_HTML]->count();
	if(htmlCount>1)
		throw Exception(PARSER_RUNTIME, 0, "multiple html parts are not supported, use file part");

	bool multipart=info.parts_count>1;
	bool alternative=textCount && htmlCount;
	// header
	char *boundary=0;
	if(multipart) {
		boundary=get_uuid_boundary();

		bool is_inline = false;
		{
			Array<Value*>& files=*info.parts[P_FILE];
			for(size_t i=0; i<files.count(); i++) {
				HashStringValue* file;
				if((file=files.get(i)->get_hash()) && get_header(*file, CID_NAME)){
					is_inline = true;
					break;
				}
			}
		}

		result << HTTP_CONTENT_TYPE_CAPITALIZED ": " << ( is_inline ? HTTP_CONTENT_TYPE_MULTIPART_RELATED : HTTP_CONTENT_TYPE_MULTIPART_MIXED ) << ";";

		// multi-part
		result << " boundary=\"" << boundary << "\"\n\nThis is a multi-part message in MIME format.";
	}

	// alternative or not
	{
		if(alternative) {
			result << "\n\n--" << boundary << "\n" // intermediate boundary
				HTTP_CONTENT_TYPE_CAPITALIZED ": multipart/alternative; boundary=\"ALT" << boundary << "\"\n";
		} 
		for(int i=0; i<2; i++) {
			PartType pt=i==0?P_TEXT:P_HTML;
			if(info.parts[pt]->count()) {
				if(alternative)
					result << "\n\n--ALT" << boundary << "\n"; // intermediate boundary
				else if(boundary)
					result << "\n\n--" << boundary << "\n";  // intermediate boundary
				if(boundary){
					info.content_type=0; // not inherited from the message or the previous part
					info.had_content_transfer_encoding=false;
				}
				result << text_value_to_string(r, pt, info.parts[pt]->get(0), info);
			}
		}
		if(alternative)
			result << "\n\n--ALT" << boundary << "--\n";
	}

	// messages
	{
		Array<Value*>& messages=*info.parts[P_MESSAGE];
		for(size_t i=0; i<messages.count(); i++) {
			if(boundary)
				result << "\n\n--" << boundary << "\n";  // intermediate boundary
			
			const String* dummy_from;
			String* dummy_to;
			Charset& mail_charset=r.charsets.mail(); // a nested message sets its own
			result << message_hash_to_string(r, messages.get(i)->get_hash(), dummy_from, false, dummy_to);
			r.charsets.set_mail(mail_charset);
		}
	}
	
	// files go last
	{
		Array<Value*>& files=*info.parts[P_FILE];
		for(size_t i=0; i<files.count(); i++) {
			if(boundary)
				result << "\n\n--" << boundary << "\n";  // intermediate boundary
			result << file_value_to_string(r, files.get(i));
		}
	}

	// tailer
	if(boundary)
		result << "\n\n--" << boundary << "--\n"; // finish boundary

	// return
	return result;
}


Value* VMail::get_element(const String& aname) {
	// $fields
#ifdef WITH_MAILRECEIVE
	if(aname==MAIL_RECEIVED_ELEMENT_NAME)
		return &vreceived;
#endif

	// $method
	if(Value* result=VStateless_class::get_element(aname))
		return result;

	return bark("%s field not found", &aname);
}
