/** @file
	Parser: plugins to xml library, controlling i/o.

	Copyright (c) 2001-2026 Art. Lebedev Studio (https://www.artlebedev.com)
	Authors: Konstantin Morshnev <moko@design.ru>, Alexandr Petrosian <paf@design.ru>
*/

#include "pa_config_includes.h"

#ifdef XML
#ifndef PA_XML_IO_H
#define PA_XML_IO_H

#define IDENT_PA_XML_IO_H "$Id: pa_xml_io.h,v 1.14 2027/01/01 20:39:32 moko Exp $"

#include "pa_string.h"
#include "pa_hash.h"

void pa_xml_io_init();

/// what the document or stylesheet being processed can't refer to
enum Xml_deny {
	XML_PARSER_CALLS = 0x1,	///< parser://method
	XML_EXTERNAL = 0x2,	///< http://, except http://localhost
	XML_FILE_WRITE = 0x4,	///< exsl:document
	XML_ALLOW_ONCE = 0x8	///< the next load is allowed: its URI is the load/transform argument, not a reference from the document
};

extern THREAD_LOCAL uint pa_xml_deny;

class Temp_xml_deny {
	uint saved;
public:
	Temp_xml_deny(uint deny) : saved(pa_xml_deny) { pa_xml_deny=deny; }
	~Temp_xml_deny() { pa_xml_deny=saved; }
};

typedef HashString<bool> HashStringBool;

HashStringBool* pa_xmlStartMonitoringDependencies();
HashStringBool* pa_xmlGetDependencies();

#endif
#endif
