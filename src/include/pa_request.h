/** @file
	Parser: request class decl.

	Copyright (c) 2001-2026 Art. Lebedev Studio (https://www.artlebedev.com)
	Authors: Konstantin Morshnev <moko@design.ru>, Alexandr Petrosian <paf@design.ru>
*/

#ifndef PA_REQUEST_H
#define PA_REQUEST_H

#define IDENT_PA_REQUEST_H "$Id: pa_request.h,v 1.298 2026/12/23 17:22:38 moko Exp $"

#include "pa_pool.h"
#include "pa_hash.h"
#include "pa_file.h"
#include "pa_wcontext.h"
#include "pa_value.h"
#include "pa_vhash.h"
#include "pa_vresponse.h"
#include "pa_stack.h"
#include "pa_request_info.h"
#include "pa_request_charsets.h"
#include "pa_sapi.h"

// externs

extern const String main_method_name;
extern const String auto_method_name;

// defines for statics

#define MAIN_CLASS_NAME "MAIN"
#define AUTO_FILE_NAME "auto.p"

// consts

const size_t pseudo_file_no__process=1;

// forwards

class Methoded;
class VMethodFrame;
class VMail;
class VForm;
class VCookie;
class VStateless_class;
class VConsole;
class WebSocket;
class VException;

extern int pa_loop_limit; // not thread local: never changes
extern int pa_array_limit; // not thread local: never changes
extern int pa_execute_recursion_limit; // not thread local: never changes
extern int pa_httpd_timeout; // not thread local: never changes
extern THREAD_LOCAL size_t pa_file_size_limit; // thread local: url-dependent
extern THREAD_LOCAL size_t pa_post_max_size; // thread local: url-dependent

class Code_cache;

/// Main workhorse.
class Request: public PA_Object {
	friend class Temp_connection;
	friend class Temp_request_self;
	friend class Temp_value_element;
	friend class Temp_recursion;
	friend class Request_context_saver;
	friend class Temp_skip;
	friend class TempSkip4Delimiter;
	friend class Exception_trace;
	friend class VException;
	friend class Code_cache_manager;

public:
	class Trace {
		const String* fname;
		Operation::Origin forigin;
	public:
		Trace(): fname(0) {}
		void clear() { fname=0; }

		Trace(const String* aname, const Operation::Origin aorigin):
			fname(aname), forigin(aorigin) {}

		const String* name() const { return fname; }
		const Operation::Origin origin() const { return forigin; }
	};

	enum Skip {
		SKIP_NOTHING,
		SKIP_CONTINUE,
		SKIP_BREAK,
		SKIP_RETURN,
		SKIP_INTERRUPTED
	};

private:
	Pool fpool;
public:
	Pool& pool() { return fpool; }

private:
	union StackItem {
		Value* fvalue;
		ArrayOperation* fops;
		VMethodFrame* fmethod_frame;
	public:
		Value& value() const { return *fvalue; }
		const String& string() const { 
			return fvalue->as_string();
		}
		ArrayOperation& ops() const { return *fops; }
		VMethodFrame& method_frame() const { return *fmethod_frame; }

		StackItem(Value& avalue): fvalue(&avalue) {}
		StackItem(ArrayOperation& aops): fops(&aops) {}
		StackItem(VMethodFrame& amethod_frame): fmethod_frame(&amethod_frame) {}
	};

	class Exception_trace: public Stack<Trace> {
		size_t fbottom;
	public:
		Exception_trace(): fbottom(0) {}

		size_t bottom_index() { return fbottom; }
		void set_bottom_index(size_t abottom) { fbottom=abottom; }
		element_type bottom_value() { return get(bottom_index()); }
		void set_range(size_t bottom, size_t top) { fbottom=bottom; fsize=top; }

		void clear() {
			fsize=fbottom=0;
		}

		bool is_empty() {
			return fsize==fbottom;
		}

		Table &table(Request &r, const String* problem_source) {
			return table(r, problem_source, bottom_index(), top_index());
		}
		Table &table(Request &r, const String* problem_source, size_t bottom, size_t top);
	};

	///@{ core data

	/// classes
	OrderedHashString<VStateless_class*> fclasses;

	/// already used files to avoid cyclic uses
	HashString<bool> used_files;
	HashString<bool> searched_along_class_path;
	/// list of all used files, Operation::file_no = index to it
	Array<String::Body> file_list;

	/// endless execute(execute(... preventing counter
	int anti_endless_execute_recursion;
	int execute_recursion_limit;
	void recursion_limit_reached();

	///@}

	/// execution stack
	Stack<StackItem> stack;

public:
	/// exception stack trace
	Exception_trace exception_trace;

	bool allow_class_replace;

	//@{ request processing status
	/// contexts
	VMethodFrame* method_frame;
	Value* rcontext;
	WContext* wcontext;
	/// current connection
	SQL_Connection* fconnection;
	//@}

private:

	int fin_cycle;
	volatile Skip fskip;       // also changed from the signal handler
	volatile int finterrupted; // set by the signal handler, if fskip was overwritten meanwhile, the next set_skip() restores SKIP_INTERRUPTED from it
	VMethodFrame* freturn_method_frame;

public:
	uint register_file(String::Body file_spec);

	const char* get_exception_cstr(const Exception& e, VException& details);

	/// @see Stack::wipe_unused
	void wipe_unused_execution_stack() {
		stack.wipe_unused();
	}

#ifdef RESOURCES_DEBUG
	/// measures
	double sql_connect_time;
	double sql_request_time;
#endif	

	Request(SAPI_Info& asapi_info, Request_info& arequest_info,
		String::Language adefault_lang ///< all tainted data default untainting lang
	);
	~Request();

	/// global classes
	OrderedHashString<VStateless_class*>& classes() { return fclasses; }
	VStateless_class* get_class(const String& name);
	VStateless_class& get_class_ref(const String& name);
	void put_class(VStateless_class *aclass){ classes().put(aclass->type(), aclass); }
	bool add_class(const char* atype, VStateless_class *aclass);

	/**
		core request processing
		BEWARE: may throw exception to you: catch it!
	*/
	void core(const char* config_filespec, const String& amain_method_name = main_method_name, const String* amain_class_name = NULL);

	/// ^response:stream[part]: the headers go with the first part
	void stream(Value& part);

	/// sends headers and sets response.started
	void start(VResponse::Started mode);

	/// executes ops
	void execute(ArrayOperation& ops); // execute.C

	template<typename Frame> void call(Frame& frame){
		VMethodFrame *saved_method_frame=method_frame;
		Value* saved_rcontext=rcontext;
		WContext *saved_wcontext=wcontext;

		rcontext=wcontext=method_frame=&frame;

		frame.call(*this);

		wcontext=saved_wcontext;
		rcontext=saved_rcontext;
		method_frame=saved_method_frame;
	}

	template<typename Frame> void call_write(Frame& frame){
		VMethodFrame *saved_method_frame=method_frame;
		Value* saved_rcontext=rcontext;

		rcontext=method_frame=&frame;

		frame.call(*this);

		rcontext=saved_rcontext;
		method_frame=saved_method_frame;
	}

	Value& construct(VStateless_class &class_value, const Method &method);

	/// execute ops with anti-recursion check
	void recursion_checked_execute(ArrayOperation& ops) {
		if(++anti_endless_execute_recursion>=execute_recursion_limit)
			recursion_limit_reached();
		execute(ops); // execute it
		anti_endless_execute_recursion--;
	}

	/// take the recovery reserve back if recursion limit is far enough
	void recursion_limit_try_restore() {
		if(execute_recursion_limit>pa_execute_recursion_limit && anti_endless_execute_recursion<pa_execute_recursion_limit/2)
			execute_recursion_limit=pa_execute_recursion_limit;
	}

	///
	void use_file_directly(const String& file_spec, bool fail_on_file_absence=true, bool with_auto_p=false);

	/// compiles the file in main class context by default
	void use_file(const String& file_name, const String* use_filespec, bool with_auto_p=false);

	/// for @USE only, calls ^use (which may be user-defined)
	void use_file(const String& file_name, const String* use_filespec, Operation::Origin origin);

	/// compiles a @a source buffer, recording it into @a code if given, or replays the cached @a code
	void use_buf(VStateless_class& aclass, const char* source, const String* main_alias, uint file_no, int line_no_offset=0, Code_cache* code=0);

	/// processes any code-junction there may be inside of @a value
	Value& process_getter(Junction& junction); // execute.C
	Value& process(Value& input_value); // execute.C
	void process_write(Value& input_value); // execute.C

	//@{ convinient helpers
	const String& process_to_string(Value& input_value) {
		return process(input_value).as_string();
	}
	//@}
	const Operation::Origin get_method_origin(const Method* method); // execute.C
	const String* get_method_filespec(const Method* method); // execute.C
	const String* get_used_filespec(uint file_no);
	
	/// appending string with it's languages
	inline void write(const String& astring) {
		wcontext->write(astring);
	}
	
	/// in [] and {} appending string if get_string is not null, else appending value
	/// in () appending string if is_string, else appending value
	inline void write(Value& avalue) {
		wcontext->write_as_string(avalue);
	}

	/// allways appending value
	inline void write_value(Value& avalue) {
		wcontext->write(avalue);
	}

	/// returns relative to @a path  path to @a file 
	const String& relative(const char* apath, const String& relative_name);

	/// decoded and normalized path of the request uri, without the query
	const char* uri_path();

	/// '/'-normalized disk path of a file name; a uri of another scheme is returned as is if allowed, otherwise throws
	const String& full_disk_path(const String& relative_name, uint allowed=0);
	/// '/'-normalized full_disk_path of a real file on disk, which does not throw: 0 for a uri or a remote, invalid or tainted file:// one
	const String* real_disk_path(const String& name);

	/// returns the mime type of 'user_file_name'
	const String& mime_type_of(const String* file_name);

	/// returns the mime type of 'user_file_name_cstr'
	const String& mime_type_of(const char* user_file_name_cstr);

	/// returns current SQL connection if any
	SQL_Connection* connection(bool fail_on_error=true) {
		if(fail_on_error && !fconnection)
			throw Exception(PARSER_RUNTIME, 0, "outside of 'connect' operator");
		return fconnection;
	}

	Skip get_skip() { return fskip; }
	void set_skip(Skip askip) { fskip=finterrupted ? SKIP_INTERRUPTED : askip; }
	void set_skip_return(VMethodFrame& amethod_frame) { freturn_method_frame=&amethod_frame; set_skip(SKIP_RETURN); }
	inline bool check_skip_break() { bool result=fskip >= SKIP_BREAK; if(fskip <= SKIP_BREAK) set_skip(SKIP_NOTHING); return result; }
	inline void check_skip_return() { if(fskip==SKIP_RETURN && method_frame==freturn_method_frame) set_skip(SKIP_NOTHING); }
	/// for signal handlers
	void interrupt() { finterrupted=1; fskip=SKIP_INTERRUPTED; }
	/// clears the interruption and throws parser.interrupted
	void throw_interrupted();

	void set_in_cycle(int adelta) { fin_cycle+=adelta; }
	bool get_in_cycle() { return fin_cycle>0; }

public:
	
	/// info from web server
	Request_info& request_info;

	/// info about ServerAPI
	SAPI_Info& sapi_info;

	/// source, client, mail charsets
	Request_charsets charsets;
	/// $date:TZ, the timezone of dates without their own one
	const char* default_tz;

	/// 'MAIN' class conglomerat & operators are methods of this class
	VStateless_class& main_class;
	/// $form:elements
	VForm& form;
	/// $mail
	VMail& mail;
	/// $response:elements
	VResponse& response;
	/// $cookie:elements
	VCookie& cookie;
	/// $console
	VConsole& console;
	/// inited in httpd mode
	WebSocket* websocket;

	/// classes configured data
	HashString<void*> classes_conf;

public: // status read methods

	VMethodFrame *get_method_frame() { return method_frame; }
	Value& get_self();

#define GET_SELF(request, type) (static_cast<type &>(request.get_self()))

	/// public for ^reflection:copy[]
	void put_element(Value& ncontext, const String& name, Value* value);

	/// for @main[] and parser://method/call
	const String* execute_method(VStateless_class& aclass, const String& method_name, Value* optional_param = 0);

	//{ for @conf[filespec] and @auto[filespec]
	bool execute_method_if_exists(VStateless_class& aclass, const String& method_name, Value* optional_param);
	bool execute_auto_method_if_exists(VStateless_class& aclass, const String& method_name, Value* optional_param);

	//}

#ifdef XML
public: // charset helpers

	/// @see Charset::transcode
	xmlChar* transcode(const String& s);
	/// @see Charset::transcode
	xmlChar* transcode(const String::Body s);
	/// @see Charset::transcode
	const String& transcode(const xmlChar* s);

#endif

private:

	/// already executed some @conf method
	bool configure_admin_done;

	void configure_admin(VStateless_class& conf_class);

	void configure();

private: // compile.C

	ArrayClass& compile(VStateless_class* aclass, const char* source, const String* main_alias, uint file_no, int line_no_offset, Code_cache* code);

private: // execute.C

	Value& get_element(Value& ncontext, const String& name);
#ifdef FEATURE_GET_ELEMENT4CALL
	Value& get_element4call(Value& ncontext, const String& name);
#endif

private: // mime types

	/// $MAIN:MIME-TYPES (table or @GET_MIME-TYPES[] property), built at the first use
	Table *mime_types;

private: // connection manipulation

	SQL_Connection* set_connection(SQL_Connection* aconnection) {
		SQL_Connection* result=fconnection;
		fconnection=aconnection;
		return result;
	}
	void restore_connection(SQL_Connection* aconnection) {
		fconnection=aconnection;
	}

private:

	void output_result(VFile* body_file, bool header_only, bool as_attachment);
};

/// Hash-compatible exception; hash is built on demand.
class VException: public VHashReference {
	Exception fexception;
	String::Body ffile;
	Value* fhandled;
	size_t ftrace_bottom, ftrace_top;
public:
	Operation::Origin origin;
	const String* problem_source;

	VException(Request& r, const Exception& e);

	override HashStringValue& hash();
	override Value* get_element(const String& name);
	override const VJunction* put_element(const String& name, Value* value);

	Value* handled();
	Table& stack(Request& r);
	void expire_trace() { ftrace_top=size_t(-1); }
};

/// Auto-object used to save request context across ^try body
class Request_context_saver {
	Request& fr;

	/// execution stack
	size_t stack;
	int anti_endless_execute_recursion;
	/// contexts
	VMethodFrame* method_frame;
	Value* rcontext;
	WContext* wcontext;
	/// current connection
	SQL_Connection* fconnection;

public:
	Request_context_saver(Request& ar) :
		fr(ar),
		stack(ar.stack.top_index()),
		anti_endless_execute_recursion(ar.anti_endless_execute_recursion),
		method_frame(ar.method_frame),
		rcontext(ar.rcontext),
		wcontext(ar.wcontext),
		fconnection(ar.fconnection) {}
	void restore() {
		fr.stack.set_top_index(stack);
		fr.anti_endless_execute_recursion=anti_endless_execute_recursion;
		fr.method_frame=method_frame, fr.rcontext=rcontext; fr.wcontext=wcontext;
		fr.fconnection=fconnection;
	}
};

///	Auto-object used for temporary changing Request::fconnection.
class Temp_connection {
	Request& frequest;
	SQL_Connection* saved_connection;
public:
	Temp_connection(Request& arequest, SQL_Connection* aconnection) :
		frequest(arequest),
		saved_connection(arequest.set_connection(aconnection)) {
	}
	~Temp_connection() {
		frequest.restore_connection(saved_connection); 
	}
};

///	Auto-object used for break out of cycle check
class InCycle {
	Request& frequest;
public:
	InCycle(Request& arequest) : frequest(arequest) {
		frequest.set_in_cycle(1);
	}
	~InCycle() {
		frequest.set_in_cycle(-1);
	}
};

///	Auto-object used for break out of cycle check
class TempSkip4Delimiter {
	Request& frequest;
	Request::Skip fskip;
	VMethodFrame* freturn_method_frame;
public:
	TempSkip4Delimiter(Request& arequest) : frequest(arequest), fskip(arequest.get_skip()), freturn_method_frame(arequest.freturn_method_frame) {
		frequest.set_skip(Request::SKIP_NOTHING);
	}
	// returns true if break required, should be called
	bool check_break() {
		if(frequest.get_skip())
			fskip=frequest.get_skip();
		else
			frequest.freturn_method_frame=freturn_method_frame;
		frequest.set_skip(fskip <= Request::SKIP_BREAK ? Request::SKIP_NOTHING : fskip);
		return fskip >= Request::SKIP_BREAK;
	}
};

///	Auto-object used for temporary changing Request::allow_class_replace.
class Temp_class_replace {
	Request& frequest;
	bool saved;
public:
	Temp_class_replace(Request& arequest, bool avalue) : frequest(arequest), saved(arequest.allow_class_replace){
		frequest.allow_class_replace=avalue;
	}
	~Temp_class_replace() {
		frequest.allow_class_replace=saved; // a nested @USE does not cancel it
	}
};

///	Auto-object used for temporarily substituting/removing elements
class Temp_value_element {
	Request& frequest;
	Value& fwhere;
	const String& fname;
	Value* saved;
public:
	Temp_value_element(Request& arequest, Value& awhere, const String& aname, Value* awhat);
	~Temp_value_element();
};

///	Auto-object that temporarily increases recursion
class Temp_recursion {
	Request& frequest;
public:
	Temp_recursion(Request& arequest) : frequest(arequest){
		frequest.anti_endless_execute_recursion++;
	}
	~Temp_recursion(){
		frequest.anti_endless_execute_recursion--;
	}
};

#endif
