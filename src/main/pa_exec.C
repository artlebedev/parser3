/** @file
	Parser: program executing for different OS-es.

	Copyright (c) 2001-2026 Art. Lebedev Studio (https://www.artlebedev.com)
	Authors: Konstantin Morshnev <moko@design.ru>, Alexandr Petrosian <paf@design.ru>

	@todo setrlimit
*/

#include "pa_config_includes.h"

#include "pa_exec.h"
#include "pa_exception.h"
#include "pa_common.h"

volatile const char * IDENT_PA_EXEC_C="$Id: pa_exec.C,v 1.119 2027/01/01 13:52:21 moko Exp $" IDENT_PA_EXEC_H;

THREAD_LOCAL int pa_exec_active_pid=0;

#ifdef _MSC_VER

#include <windows.h>
#include "pa_request.h"
#include "pa_convert_utf.h"

const UTF16* pa_utf16_encode(const char* in, Charset& source_charset);

// a new string converted from the source charset, a byte which is not UTF-8 becomes '?'
static wchar_t* to_wide(const char* str) {
	Charset& source=pa_thread_request().charsets.source();
	return (wchar_t*)pa_utf16_encode(source.isUTF8() ? fixUTF8(str) : str, source);
}

/// this func from http://www.ccas.ru/~posp/popov/spawn.htm
static DWORD CreateHiddenConsoleProcess(wchar_t *szCmdLine,
					LPCTSTR szScriptFileSpec,
					wchar_t *szEnv,
					PROCESS_INFORMATION* ppi, 
					LPHANDLE phInWrite,
					LPHANDLE phOutRead,
					LPHANDLE phErrRead)
{
	DWORD result=0;
	BOOL fCreated;
	STARTUPINFOW si;
	SECURITY_ATTRIBUTES sa={0};
	HANDLE hInRead;
	HANDLE hOutWrite;
	HANDLE hErrWrite;
	
	// Create pipes
	// initialize security attributes for handle inheritance (for WinNT)
	sa.nLength=sizeof(sa);
	sa.bInheritHandle=TRUE;
	sa.lpSecurityDescriptor=NULL;
	
	// create STDIN pipe
	if(!CreatePipe(&hInRead, phInWrite, &sa, 0))
		goto error;

	// Ensure the write handle to the pipe for STDIN is not inherited. 
	if (!SetHandleInformation(*phInWrite, HANDLE_FLAG_INHERIT, 0))
		goto error;

	// create STDOUT pipe
	if(!CreatePipe(phOutRead, &hOutWrite, &sa, 0))
		goto error;
	
	// Ensure the read handle to the pipe for STDOUT is not inherited.
	if (!SetHandleInformation(*phOutRead, HANDLE_FLAG_INHERIT, 0))
		goto error;

	// create STDERR pipe
	if(!CreatePipe(phErrRead, &hErrWrite, &sa, 0))
		goto error;
	
	// Ensure the read handle to the pipe for STDERR is not inherited.
	if (!SetHandleInformation(*phErrRead, HANDLE_FLAG_INHERIT, 0))
		goto error;

	// process startup information
	memset(&si, 0, sizeof(si));
	si.cb=sizeof(si); 
	si.dwFlags=STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
	// child process' console must be hidden for Win95 compatibility
	si.wShowWindow=SW_HIDE;
	// assign "other" sides of pipes
	si.hStdInput=hInRead;
	si.hStdOutput=hOutWrite;
	si.hStdError=hErrWrite;
	
	// calculating script's directory
	char dir[MAX_STRING];
	pa_strncpy(dir, szScriptFileSpec, MAX_STRING);
	rsplit(dir,"/\\"); // trim filename
	
	// Create a child process (suspended)
	fCreated=CreateProcessW(NULL,
		szCmdLine,
		NULL,
		NULL,
		TRUE,
		CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
		szEnv,
		to_wide(dir),
		&si,
		ppi);
	if(!fCreated)
		result=GetLastError();
	
	CloseHandle(hInRead);
	CloseHandle(hOutWrite);
	CloseHandle(hErrWrite);
	
	if(!fCreated)
		goto error;
	
	return result;
	
error:
	if(!result/*yet*/)
		result=GetLastError(); // get it
	
	CloseHandle(*phInWrite);
	CloseHandle(*phOutRead);
	CloseHandle(*phErrRead);
	
	return result;
}

static int get_exit_status(HANDLE hProcess) {
	DWORD dwExitCode = 0;
	if(!GetExitCodeProcess(hProcess, &dwExitCode))
		return -1;
	if(dwExitCode != STILL_ACTIVE)
		return dwExitCode;
	// wait for 1 second for process to exit
	if(WaitForSingleObject(hProcess, 1000) != WAIT_OBJECT_0)
		return -2;
	if(!GetExitCodeProcess(hProcess, &dwExitCode))
		return -1;
	return dwExitCode;
}

static void write_pipe(HANDLE hInWrite, const char *str, size_t length) {
	while(length>0) {
		DWORD size=0;
		if(!WriteFile(hInWrite, str, (DWORD)min(length, (size_t)INT_MAX), &size, NULL) || !size)
			break;
		str+=size;
		length-=size;
	}
}

static void read_pipe(String& result, HANDLE hOutRead, String::Language lang) {
	while(true) {
		char *buf=new(PointerFreeGC) char[MAX_STRING+1];
		DWORD size=0;
		if(!ReadFile(hOutRead, buf, MAX_STRING, &size, NULL) || !size) 
			break;
		buf[size]=0;
		result.append_know_length(buf, size, lang);
	}
}

static void read_pipe(File_read_result& result, HANDLE hOutRead) {

	char *buf=(char*)pa_malloc(MAX_STRING+1);
	size_t bufsize = MAX_STRING;

	result.headers = 0;
	result.length = 0;
	result.str = 0;
	result.success = false;

	while(true) {
		DWORD size=0;
		if(!ReadFile(hOutRead, buf + result.length, (DWORD)min(bufsize - result.length, (size_t)INT_MAX), &size, NULL) || !size)
			break;
		result.length += size;
		if(result.length >= bufsize){
			bufsize *= 2;
			buf=(char*)pa_realloc(buf, bufsize+1);
		}
		result.str=buf;
	}
}

// nothing to split or interpret for cmd.exe or the program
static bool arg_safe(const char *arg) {
	if(!*arg)
		return false; // empty argument should be passed as ""
	for(const char *p=arg; *p; p++)
		if(!((*p>='a' && *p<='z') || (*p>='A' && *p<='Z') || (*p>='0' && *p<='9') || strchr("-_./\\:@+", *p)))
			return false;
	return true;
}

static bool arg_quoted(const char *arg) {
	size_t length=strlen(arg);
	return length>=2 && arg[0]=='"' && arg[length-1]=='"' && !memchr(arg+1, '"', length-2);
}

// an option without chars for cmd.exe to interpret and with paired quotes, without \" [CRT treats it as an escaped quote, cmd.exe as a quote]
static bool arg_safe_option(const char *arg) {
	if(arg[0]!='-' || strpbrk(arg, "&|<>^()%!") || strstr(arg, "\\\""))
		return false;
	bool quoted=false;
	for(const char *p=arg; *p; p++)
		if(*p=='"'){
			if(quoted && p[1]=='"')
				return false; // "" inside quotes is a quote for ucrt, but closes the quotes for msvcrt.dll and CommandLineToArgvW
			quoted=!quoted;
		}
	return !quoted;
}

// cmd.exe expands %var% in .bat and .cmd arguments even in quotes, thus '%' becomes "%%cd:~,%",
// where "%cd:~,%" is expanded to nothing [an empty substring of the current directory] and %var% is never formed
static const char* bat_escape(const char *arg) {
	size_t count=0;
	for(const char *p=arg; *p; p++)
		if(*p=='%')
			count++;
	if(!count)
		return arg;

	char *result=(char *)pa_malloc(strlen(arg) + count*7 + 1);
	char *dest=result;
	for(const char *p=arg; *p; p++)
		if(*p=='%'){
			memcpy(dest, "%%cd:~,%", 8);
			dest+=8;
		} else
			*dest++=*p;
	*dest='\0';
	return result;
}

static const char* arg_quote(const char *arg, bool bat) {
	if (bat)
		arg = bat_escape(arg);
	if (arg_safe(arg))
		return arg; // cmd.exe takes everything after /c verbatim, thus quoted "/c" leaves a stray quote

	if (arg_safe_option(arg))
		return arg; // safe options are not quoted as before bug #1239 fixed
	if (arg_quoted(arg))
		arg = pa_strdup(arg + 1, strlen(arg) - 2); // quoted by the user, as was required before bug #1239 fixed, but without quotes inside, is quoted again to double a trailing backslash

	// " is doubled for cmd.exe, as it does not know \" and thus never leaves the quoted string,
	// and is escaped as \" for other programs, as only ucrt reads "" inside quotes as a quote;
	// backslashes before " and before the closing quote are doubled, as CRT treats \" as an escaped quote
	size_t length = 0;
	size_t backslashes = 0;
	for(const char *src = arg; *src; src++){
		length++;
		if(*src == '\\'){
			backslashes++;
			continue;
		}
		if(*src == '"')
			length += backslashes + 1;
		backslashes = 0;
	}
	length += backslashes + 2; // opening and closing quotes

	char *result = (char *)pa_malloc(length + 1);
	char *dest = result;

	*dest++ = '"';

	backslashes = 0;
	for(const char *src = arg; *src; src++){
		char c = *src;
		if(c == '\\'){
			backslashes++;
		} else {
			if(c == '"'){
				for(; backslashes; backslashes--)
					*dest++ = '\\';
				*dest++ = bat ? '"' : '\\';
			}
			backslashes = 0;
		}
		*dest++ = c;
	}
	for(; backslashes; backslashes--)
		*dest++ = '\\';

	*dest++ = '"';
	*dest = '\0';
	return result;
}

// file names are '/' separated internally, but cmd.exe fails on C:/Windows/System32/cmd.exe
static const char* exe_quote(const char* file_spec_cstr) {
	char* result=pa_strdup(file_spec_cstr);
	for(char* p=result; *p; p++)
		if(*p=='/')
			*p='\\';
	if(arg_safe(result))
		return result;
	String string("\"");
	string << result << "\"";
	return string.cstr();
}

static const char* buildCommand(const char* file_spec_cstr, const ArrayString& argv) {
	const char* exe=exe_quote(file_spec_cstr);
	const char* result=exe;
	const char* name=strrpbrk(file_spec_cstr, "/\\");
	name=name ? name+1 : file_spec_cstr;
	const char* ext=strrchr(name, '.');
	bool bat=!strcasecmp(name, "cmd.exe") || !strcasecmp(name, "cmd") || (ext && (!strcasecmp(ext, ".bat") || !strcasecmp(ext, ".cmd"))); // cmd.exe [CreateProcess adds .exe] or run by cmd.exe
	if(FILE *f=pa_fopen(file_spec_cstr, "r")) {
		try {
		char buf[MAX_STRING];
		size_t size=fread(buf, 1, MAX_STRING-1, f);
		if(size>2) {
			buf[size]=0;
			if(strncmp(buf, "#!", 2)==0) {
				const char* begin=buf+2;
				while(*begin==' ') // alx: were an old magic for some linux-es
					begin++;
				if(const char *end=strchr(begin, '\n')) {
					String string(pa_strdup(begin, end-begin));
					string << " " << exe;
					result=string.cstr();
					bat=false; // run by the interpreter
				}
			}
		}
		} catch(...) {
			fclose(f);
			rethrow;
		}
		fclose(f);
	}

	{ // appending argv
		String string(result);
		for(size_t i=0; i<argv.count(); i++) {
			string << " ";
			string << arg_quote(argv[i]->cstr(), bat);
		}
		result=string.cstr();
	}

	return result;
}

#else

static pid_t execve_piped(const char* file_spec_cstr, 
			char * const argv[], char * const env[],
			int *pipe_in, int *pipe_out, int *pipe_err) {
	pid_t pid;
	int in_fds[2];
	int out_fds[2];
	int err_fds[2];
	int save_errno;
	
	if(pipe_in && pipe(in_fds)<0) {
		save_errno=errno;
		errno=save_errno;
		return 0;
	}
	
	if(pipe_out && pipe(out_fds)<0) {
		save_errno=errno;
		if(pipe_in) {
			close(in_fds[0]); close(in_fds[1]);
		}
		errno=save_errno;
		return 0;
	}
	
	if(pipe_err && pipe(err_fds)<0) {
		save_errno=errno;
		if(pipe_in) {
			close(in_fds[0]); close(in_fds[1]);
		}
		if(pipe_out) {
			close(out_fds[0]); close(out_fds[1]);
		}
		errno=save_errno;
		return 0;
	}
	
	if((pid=fork())<0) {
		save_errno=errno;
		if(pipe_in) {
			close(in_fds[0]); close(in_fds[1]);
		}
		if(pipe_out) {
			close(out_fds[0]); close(out_fds[1]);
		}
		if(pipe_err) {
			close(err_fds[0]); close(err_fds[1]);
		}
		errno=save_errno;
		return -1;
	}
	
	if(!pid) {
		/* Child process */
		
		if(pipe_out) {
			close(out_fds[0]);
			dup2(out_fds[1], STDOUT_FILENO);
			close(out_fds[1]);
		}
		
		if(pipe_in) {
			close(in_fds[1]);
			dup2(in_fds[0], STDIN_FILENO);
			close(in_fds[0]);
		}
		
		if(pipe_err) {
			close(err_fds[0]);
			dup2(err_fds[1], STDERR_FILENO);
			close(err_fds[1]);
		}
		
		/* grabbed this from Apache source: */
		/*  HP-UX SIGCHLD fix goes here, if someone will remind me what it is... */
		signal(SIGCHLD, SIG_DFL);	/* Was that it? */
	
		// chdir to script's directory
		char dir[MAXPATH];
		pa_strncpy(dir, file_spec_cstr, MAXPATH);
		rsplit(dir,'/'); // trim filename
		PA_UNUSED int ignore_result=chdir(dir);

		// put the child in its own process group so the response timeout can kill it and its children
		setpgid(0, 0);

		//  execute
		execve(file_spec_cstr, argv, env);
		exit(-errno);
	}
	
	/* Parent process */

	setpgid(pid, pid); // repeat in the parent in case the timeout fires before the child calls setpgid()
	
	if(pipe_out) {
		close(out_fds[1]);
		*pipe_out=out_fds[0];
	}
	
	if(pipe_in) {
		close(in_fds[0]);
		*pipe_in=in_fds[1];
	}
	
	if(pipe_err) {
		close(err_fds[1]);
		*pipe_err=err_fds[0];
	}

	return pid;
}

class Temp_exec_pid {
public:
	Temp_exec_pid(pid_t pid) { pa_exec_active_pid=pid; }
	~Temp_exec_pid() { pa_exec_active_pid=0; }
};

static int get_exit_status(int pid) {
	int status=0;
	pid_t cid;
	while ((cid=waitpid(pid, &status, WUNTRACED)) == -1 && errno == EINTR);	
	if(!cid)
		return -1;
	return WIFEXITED(status) ? 
		WEXITSTATUS(status) : -2;
}

static void write_pipe(int file, const char *str, size_t length){
	// one write() can be partial: GC stops the threads with signals, linux writes 2 GB at most
	while(length>0) {
		ssize_t size=write(file, str, length);
		if(size<=0)
			break;
		str+=size;
		length-=size;
	}
}

static void read_pipe(String& result, int file, String::Language lang){
	while(true) {
		char *buf=new(PointerFreeGC) char[MAX_STRING+1];
		ssize_t length=read(file, buf, MAX_STRING);
		if(length<=0)
			break;
		buf[length]=0;
		result.append_know_length(buf, length, lang);
	}
}

static void read_pipe(File_read_result& result, int file){
	char *buf=(char*)pa_malloc(MAX_STRING+1);
	size_t bufsize = MAX_STRING;

	result.headers = 0;
	result.length = 0;
	result.str = 0;
	result.success = false;

	while(true) {
		ssize_t size=read(file, buf + result.length, bufsize - result.length);
		if(size <= 0)
			break;
		result.length += size;
		if(result.length >= bufsize){
			bufsize *= 2;
			buf=(char*)pa_realloc(buf, bufsize+1);
		}
		result.str=buf;
	}
}

#endif

#ifndef DOXYGEN
struct Append_env_pair_info {
#ifdef _MSC_VER
	wchar_t **env_ref;
	size_t length; // of all the pairs with their zeros
#else
	char **env_ref;
#endif
};
#endif

static void append_env_pair(HashStringString::key_type key, HashStringString::value_type value,
		Append_env_pair_info *info) {
	String::Body body;
	body << key << "=" << value.cstr();

#ifdef _MSC_VER
	wchar_t *pair=to_wide(body.cstr());
	info->length+=wcslen(pair)+1;
	*(info->env_ref++)=pair;
#else
	*(info->env_ref++)=body.cstrm();
#endif
}

// NOTE: pipes are processed one by one, to avoid io deadlock the executed program should read the whole stdin first, then write to stdout, then to stderr

PA_exec_result pa_exec(bool forced_allow, const String& file_spec, const HashStringString* env, const ArrayString& argv, String::C in) {
	PA_exec_result result;

#ifdef NO_PA_EXECS
	if(!forced_allow)
		throw Exception(PARSER_RUNTIME, &file_spec, "parser execs are disabled [recompile parser without --disable-execs configure option]");
#endif

#ifdef _MSC_VER

	PROCESS_INFORMATION pi;	
	HANDLE hInWrite, hOutRead, hErrRead;

	// file name, argv and env are in the source charset [not transcoded to $.charset under Windows]
	const char* script_spec_cstr=file_spec.taint_cstr(String::L_FILE_SPEC);
	wchar_t* cmd=to_wide(buildCommand(script_spec_cstr, argv));
	wchar_t* env_block=0;
	if(env) {
		wchar_t **pairs=new(PointerGC) wchar_t *[env->count()+1/*0*/];
		Append_env_pair_info info={pairs, 0};
		env->for_each(append_env_pair, &info);
		*info.env_ref=0;

		// unicode environment block: zero terminated "name=value" pairs and the terminating zero
		env_block=(wchar_t*)pa_malloc_atomic((info.length+2)*sizeof(wchar_t));
		wchar_t *dest=env_block;
		for(wchar_t **pair=pairs; *pair; pair++){
			size_t pair_length=wcslen(*pair)+1; // with its zero
			memcpy(dest, *pair, pair_length*sizeof(wchar_t));
			dest+=pair_length;
		}
		dest[0]=dest[1]=0; // the terminating zero, an empty block needs two
	}
	if(DWORD error=CreateHiddenConsoleProcess(cmd, script_spec_cstr, env_block, &pi, &hInWrite, &hOutRead, &hErrRead)) {
		char szErrorDesc[MAX_STRING];
		const char* param="the file you tried to run";
		size_t error_size=FormatMessage(
			FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_ARGUMENT_ARRAY , NULL, error,
			MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL),
			szErrorDesc, sizeof(szErrorDesc), (va_list *)&param);
		if(error_size>3) // ".\r\n"
			szErrorDesc[error_size-3]=0;

		throw Exception("file.execute", &file_spec, "exec failed - %s (%u). Consider adding shbang line (#!x:\\interpreter\\command line)", error_size ? szErrorDesc : "<unknown>", error);
	} else {
		write_pipe(hInWrite, in.str, in.length);
		CloseHandle(hInWrite);
		read_pipe(result.out, hOutRead);
		CloseHandle(hOutRead);
		read_pipe(result.err, hErrRead, String::L_TAINTED);
		CloseHandle(hErrRead);
		result.status=get_exit_status(pi.hProcess);
		// We must close the handles to the new process and its main thread
		// to prevent handle and memory leaks.
		CloseHandle(pi.hProcess);
		CloseHandle(pi.hThread);
	}

#else

	// execve needs non const
	char* file_spec_cstr=file_spec.taint_cstrm(String::L_FILE_SPEC); 

	int pipe_write, pipe_read, pipe_err;

	if(!forced_allow) {
		struct stat finfo;
		if(pa_stat(file_spec_cstr, &finfo)!=0)
			throw Exception("file.missing", &file_spec, "stat failed: %s (%d)%s", strerror(errno), errno, actual_filename(file_spec, file_spec_cstr));

		check_safe_mode(finfo, file_spec, file_spec_cstr);
	}

	char* argv_cstrs[1+100+1]={file_spec_cstr, 0};
	const int argv_size=argv.count();
	const int argv_max=sizeof(argv_cstrs)/sizeof(argv_cstrs[0])-1-1;
	if(argv_size>argv_max)
		throw Exception(PARSER_RUNTIME, &file_spec, "too many arguments (%d > max %d)", argv_size, argv_max);
	for(int i=0; i<argv_size; i++)
		argv_cstrs[1+i]=argv[i]->cstrm();
	argv_cstrs[1+argv_size]=0;

	char **env_cstrs;
	if(env) {
		env_cstrs=new(PointerGC) char *[env->count()+1/*0*/];
		Append_env_pair_info info={env_cstrs}; 
		env->for_each(append_env_pair, &info);
		*info.env_ref=0;
	} else
		env_cstrs=0;

	pid_t pid=execve_piped(
		file_spec_cstr,
		argv_cstrs, env_cstrs,
		&pipe_write, &pipe_read, &pipe_err);
	if(pid>0) {
		// child running
		Temp_exec_pid temp(pid);
		write_pipe(pipe_write, in.str, in.length);
		close(pipe_write);
		read_pipe(result.out, pipe_read);
		close(pipe_read);
		read_pipe(result.err, pipe_err, String::L_TAINTED);
		close(pipe_err);

		result.status=get_exit_status(pid); // negative may mean "-errno[execl()]"
	} else { 
		const char* str=strerror(errno);
		throw Exception("file.execute", &file_spec, "%s error: %s (%d)", pid<0?"fork":"pipe", str?str:"<unknown>", errno); 
	}
#endif

	return result;
}
