/** @file
	Parser: plugins to xml library, controlling i/o; implementation

	Copyright (c) 2001-2026 Art. Lebedev Studio (https://www.artlebedev.com)
	Authors: Konstantin Morshnev <moko@design.ru>, Alexandr Petrosian <paf@design.ru>
*/

#include "pa_xml_io.h"

#ifdef XML

volatile const char * IDENT_PA_XML_IO_C="$Id: pa_xml_io.C,v 1.52 2027/01/02 00:44:57 moko Exp $" IDENT_PA_XML_IO_H;

#include "libxml/uri.h"
#include "libxslt/extensions.h"

#include "pa_threads.h"
#include "pa_globals.h"
#include "pa_request.h"

THREAD_LOCAL HashStringBool* xml_dependencies = NULL; // every TLS should be referenced elsewhere, or GC will collect it

THREAD_LOCAL uint pa_xml_deny = XML_PARSER_CALLS | XML_EXTERNAL | XML_FILE_WRITE;
static THREAD_LOCAL bool loading_dtd = false; // set by pa_xmlLoader before each load, so needs no restoring

static void add_dependency(const char *url) { 
	if(xml_dependencies) // do we need to monitor now?
		xml_dependencies->put(url, true);
}

HashStringBool* pa_xmlStartMonitoringDependencies() {
	return xml_dependencies=new HashStringBool; // to keep another reference on TLS
}

void pa_xmlStopMonitoringDependencies() { 
	xml_dependencies=NULL;
}

HashStringBool* pa_xmlGetDependencies() {
	HashStringBool* result=xml_dependencies;
	xml_dependencies=NULL;
	return result;
}

#ifndef DOXYGEN
struct MemoryStream : public PA_Allocated {
	const char* m_buf;
	size_t m_size;
	size_t m_position;

	MemoryStream(const char *a_buf) : m_buf(a_buf), m_size(strlen(m_buf)), m_position(0) {}

	int read(char* a_buffer, size_t a_size) {
		size_t left=m_size-m_position;
		if(!left)
			return 0;

		size_t to_read=min(a_size, left);
		memcpy(a_buffer, m_buf+m_position, to_read);
		m_position+=to_read;
		return to_read;
	}

};
#endif

static void* access_denied(const char* message) {
	if(!xmlHaveGenericErrors()) // xmlFileOpenWrite is called twice, with unescaped and original name
		xmlGenericError(xmlGenericErrorContext, "%s\n", message);
	return 0;
}

static xmlExternalEntityLoader default_loader;

static xmlParserInput* pa_xmlLoader(const char* url, const char* id, xmlParserCtxt* ctxt) {
	loading_dtd=ctxt && ctxt->inSubset==2;

	uint deny=pa_xml_deny;
	if(deny & XML_ALLOW_ONCE)
		pa_xml_deny=0;
	xmlParserInput* result=default_loader(url, id, ctxt);
	pa_xml_deny=deny & ~XML_ALLOW_ONCE;
	return result;
}

static bool is_external(const char* afilename) {
#ifdef WIN32
	if((afilename[0]=='/' || afilename[0]=='\\') && (afilename[1]=='/' || afilename[1]=='\\')) // \\server\share
		return true;
#endif
	return afilename[0] && afilename[1]!=':' && strstr(afilename, "://");
}

/// file:/path, file:///path, file://localhost/path -> /path
static const char* skip_file_scheme(const char* afilename) {
	if(!strncmp(afilename, "file://", 7)) {
		const String* path=file_uri_to_path(*new String(afilename));
		return path ? path->cstr() : afilename+7;
	}
	if(!strncmp(afilename, "file:/", 6))
		return is_os_absolute_path(afilename+6) ? afilename+6 : afilename+5;
	return afilename;
}

static int xmlFileMatchMonitor(const char* /*file_spec_cstr*/) {
	return 1; // always intercept, causing xmlFileOpenMonitor to be called
}

/**
 * xmlFileOpenMonitor:
 * afilename:  the URI for matching
 *
 * http://localhost/abc -> $ENV{DOCUMENT_ROOT}/abc | ./abc
 *
 * Returns an I/O context or NULL in case of error
 */
static void *xmlFileOpenMonitor(const char* afilename) {
#ifdef PA_SAFE_MODE
//copied from libxml/catalog.c
#	define XML_XML_DEFAULT_CATALOG "file:///etc/xml/catalog"
	// disable attempts to consult default catalog [usually, that file belongs to other user/group]
	if(strcmp(afilename, XML_XML_DEFAULT_CATALOG)==0)
		return 0;
#endif

	Request& r=pa_thread_request();
	if(!strncmp(afilename, "http://localhost", 16)) {
		const char* document_root=r.request_info.document_root;
		if(!document_root)
			document_root=".";
		afilename=pa_strcat(document_root, &afilename[16]);
	} else {
		if(strncmp(afilename, "http://", 7)) {
			afilename=skip_file_scheme(afilename);
			if(strchr(afilename, '%') && !entry_exists(afilename)) // relative URIs are escaped by the library
				afilename=xmlURIUnescapeString(afilename, 0, 0);
		}
		if(is_external(afilename)) {
			if(pa_xml_deny & XML_EXTERNAL) {
				if(loading_dtd) // the document usually can be parsed without it
					return new MemoryStream("");
				return access_denied("external resources are disabled, use $.external(true) option to enable");
			}
			pa_xmlStopMonitoringDependencies(); // external stylesheet should not be cached
			if(strstr(afilename, "://") && strncmp(afilename, "http://", 7))
				return 0; // plug out [do not handle other prefixes]
		}
		afilename=pa_strdup(afilename);
	}

	add_dependency(afilename);

	const char *buf;
	try {
		buf=file_load_text(r, *new String(afilename),
			true /*fail_on_read_problem*/,
			0 /*params*/,
			false /*don't transcode result because it must be fit with @encoding value!*/);
	} catch(const Exception& e) {
		if(strcmp(e.type(), "file.missing")==0)
			return 0; // let the library report an error properly

		buf=e.comment();
	} catch(...) {
		buf="xmlFileOpen_ReadIntoStream: unknown error";
	}
	return (void *)new MemoryStream(buf);
}

static int xmlFileMatchMethod(const char* filename) {
	return !strncmp(filename, "parser://", 9 /*strlen("parser://"), and check xmlFileOpenMethod*/);
}

/// parser://method/param/here -> ^MAIN:method[/params/here]
static void *xmlFileOpenMethod (const char* afilename) {
	if(pa_xml_deny & XML_PARSER_CALLS)
		return access_denied("parser:// calls are disabled, use $.parser-calls(true) option to enable");

	pa_xmlStopMonitoringDependencies(); // stylesheet will not be cached

	const char* buf;
	try {
		Request& r=pa_thread_request();

		char* s=pa_strdup(afilename+9 /*strlen("parser://")*/);
		const char* method_cstr=lsplit(&s, '/');
		const String* method=new String(method_cstr);
		String::Body param_body("/");
		if(s)
			param_body.append_know_length(s, strlen(s));

		const String *body=r.execute_method(r.main_class, *method, new VString(param_body));
		if(!body)
			throw Exception(0, new String(afilename), "'%s' method not found in %s class", method_cstr, MAIN_CLASS_NAME);
		buf=body->untaint_cstr(String::L_XML);
	} catch(const Interrupted_exception& e) {
		pa_thread_request().interrupt(); // can't be rethrown through the library and is already cleared, so set again to be thrown when the library returns
		buf=e.comment();
	} catch(const Exception& e) {
		buf=e.comment();
	} catch(...) {
		buf="xmlFileOpenLocalhost: unknown error";
	}
	return (void *)new MemoryStream(buf);
}

/**
 * pa_xmlFileReadMethod:
 * @context:  the I/O context
 * @buffer:  where to drop data
 * @len:  number of bytes to write
 *
 * Read @len bytes to @buffer from the I/O channel.
 *
 * Returns the number of bytes written
 */
static int pa_xmlFileReadMethod (void* context, char* buffer, int len){
	MemoryStream& stream=*static_cast<MemoryStream*>(context);
	return stream.read(buffer, len);
}

static int pa_xmlFileCloseMethod (void* /*context*/) {
	return 0;
}

static int xmlFileMatchWrite(const char* /*file_spec_cstr*/) {
	return 1; // always intercept, causing xmlFileOpenWrite to be called
}

/// exsl:document and others
static void *xmlFileOpenWrite(const char* afilename) {
	if(pa_xml_deny & XML_FILE_WRITE)
		return access_denied("writing files is disabled, use $.file-write(true) option to enable");
	FILE* result=pa_fopen(skip_file_scheme(afilename), "wb");
	return result ? result : access_denied(strerror(errno));
}

static int pa_xmlFileWriteMethod(void* context, const char* buffer, int len) {
	return fwrite(buffer, 1, len, (FILE*)context);
}

static int pa_xmlFileCloseWriteMethod(void* context) {
	return fclose((FILE*)context);
}

void pa_xml_io_init() {
	// remove default callbacks to prevent the library from opening files by itself, bypassing safe mode
	xmlCleanupInputCallbacks();
	xmlCleanupOutputCallbacks();

	default_loader=xmlGetExternalEntityLoader();
	xmlSetExternalEntityLoader(pa_xmlLoader);

	xmlRegisterOutputCallbacks(xmlFileMatchWrite, xmlFileOpenWrite, pa_xmlFileWriteMethod, pa_xmlFileCloseWriteMethod);

	// file open monitorer [for xslt cacher]
	// safe mode checker, always fail match, but checks non-"://" there
	xmlRegisterInputCallbacks(xmlFileMatchMonitor, xmlFileOpenMonitor, pa_xmlFileReadMethod, pa_xmlFileCloseMethod);

	// parser://method/param/here -> ^MAIN:method[/params/here] - should be last to be called first
	xmlRegisterInputCallbacks(xmlFileMatchMethod, xmlFileOpenMethod, pa_xmlFileReadMethod, pa_xmlFileCloseMethod);
}

#endif
