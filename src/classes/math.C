/** @file
	Parser: @b math parser class.

	Copyright (c) 2001-2026 Art. Lebedev Studio (https://www.artlebedev.com)
	Authors: Konstantin Morshnev <moko@design.ru>, Alexandr Petrosian <paf@design.ru>

	portions from gen_uuid.c,
	Copyright (C) 1996, 1997, 1998, 1999 Theodore Ts'o.
*/

#include "pa_vmethod_frame.h"
#include "pa_common.h"
#include "pa_int.h"
#include "pa_base64.h"
#include "pa_vint.h"
#include "pa_vmath.h"
#include "pa_vfile.h"
#include "pa_request.h"
#include "pa_charset.h"
#include "pa_md5.h"
#include "pa_sha1.h"
#include "pa_sha2.h"
#include "pa_xxhash.h"
#include "pa_random.h"

#ifdef HAVE_CRYPT
extern "C" char *crypt(const char* , const char* );
#endif

volatile const char * IDENT_MATH_C="$Id: math.C,v 1.120 2026/12/27 02:12:08 moko Exp $";

// defines

#define MAX_SALT 8

// class

class MMath: public Methoded {
public: // Methoded
	bool used_directly() { return false; }

public:
	MMath();
};

// global variables

DECLARE_CLASS_VAR(math, new MMath);

// methods

static void _random(Request& r, MethodParams& params) {
	double top=params.as_double(0, "range must be expression", r);
	if(top<1 || top>INT_MAX)
		throw Exception(PARSER_RUNTIME, 0, "top(%.15g) must be [1..%u]", top, INT_MAX);
	r.write(*new VInt(_random(uint(top))));
}


typedef double(*math1_func_ptr)(double);
static double frac(double param) { return param-trunc(param); }
static double degrees(double param) { return param /PI *180; }
static double radians(double param) { return param /180 *PI; }

static void math1(Request& r, MethodParams& params, math1_func_ptr func) {
	double param=params.as_double(0, "parameter must be expression", r);
	double result=func(param);
	r.write(*new VDouble(result));
}

#define MATH1(name) \
	static void _##name(Request& r, MethodParams& params) {\
		math1(r, params, &name);\
	}

#define MATH1P(name_parser, name_c) \
	static void _##name_parser(Request& r, MethodParams& params) {\
		math1(r, params, &name_c);\
	}

MATH1(round)
MATH1(floor)
MATH1P(ceiling, ceil)
MATH1(trunc)
MATH1(frac)
MATH1P(abs, fabs)
MATH1(sign)
MATH1(exp)
MATH1(log)
MATH1(log10)
MATH1(sin)
MATH1(asin)
MATH1(cos)
MATH1(acos)
MATH1(tan)
MATH1(atan)
MATH1(degrees)
MATH1(radians)
MATH1(sqrt)


typedef double (*math2_func_ptr)(double, double);
static void math2(Request& r, MethodParams& params, math2_func_ptr func) {
	double a=params.as_double(0, "parameter must be expression", r);
	double b=params.as_double(1, "parameter must be expression", r);
	double result=func(a, b);
	r.write(*new VDouble(result));
}

#define MATH2(name) \
	static void _##name(Request& r, MethodParams& params) {\
		math2(r, params, &name);\
	}

MATH2(pow)
MATH2(atan2)

static void _eq(Request& r, MethodParams& params) {
	double a=params.as_double(0, "parameter must be expression", r);
	double b=params.as_double(1, "parameter must be expression", r);
	uint64_t max_ulp=ULP_EQ_DEFAULT_DIST;
	if(params.count() == 3) {
		int max_ulp_param=params.as_int(2, "max distance must be integer", r);
		if(max_ulp_param < 0)
			throw Exception(PARSER_RUNTIME, 0, "max distance must not be negative");
		max_ulp=max_ulp_param;
	}
	r.write(VBool::get(ulp_eq_double(a, b, max_ulp)));
}

static void _min(Request& r, MethodParams& params) {
	double result=params.as_double(0, "parameter must be expression", r);
	for(size_t i=1; i<params.count(); i++) {
		double value=params.as_double(i, "parameter must be expression", r);
		if(value<result)
			result=value;
	}
	r.write(*new VDouble(result));
}

static void _max(Request& r, MethodParams& params) {
	double result=params.as_double(0, "parameter must be expression", r);
	for(size_t i=1; i<params.count(); i++) {
		double value=params.as_double(i, "parameter must be expression", r);
		if(value>result)
			result=value;
	}
	r.write(*new VDouble(result));
}

inline bool is_salt_body_char(unsigned char c) {
	return pa_isalnum(c) || c == '.' || c=='/';
}

static size_t calc_prefix_size(const char* salt) {
	if(strlen(salt)) {
		if(!is_salt_body_char((unsigned char)salt[0])) { // $...  {...
			const char* cur=salt+1; // skip
			while(is_salt_body_char((unsigned char)*cur++)) // ...$  ...}
				;
			return cur-salt;
		} else
			return 0;
	} else
		return 0;
}
static void _crypt(Request& r, MethodParams& params) {
	const char* password=params.as_string(0, "password must be string").cstr();
	const char* maybe_bodyless_salt=params.as_string(1, "salt must be string").cstr();

	size_t prefix_size=calc_prefix_size(maybe_bodyless_salt);
	const char* normal_salt;
	char normalize_buf[MAX_STRING];
	if(prefix_size==strlen(maybe_bodyless_salt)) { // bodyless?
		pa_strncpy(normalize_buf, maybe_bodyless_salt, MAX_STRING-MAX_SALT);
		char *cur=normalize_buf+strlen(normalize_buf);
		// sould add up MAX_SALT random chars
		static unsigned char itoa64[] =         /* 0 ... 63 => ASCII - 64 */
		"./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
		for(int i=0; i<MAX_SALT; i++)
			*cur++=itoa64[_random(64)];
		*cur=0;
		normal_salt=normalize_buf;
	} else
		normal_salt=maybe_bodyless_salt;

	/* FreeBSD style MD5 string 
	*/
	if(strncmp(normal_salt, PA_MD5PW_ID, PA_MD5PW_IDLEN) == 0) {
		const size_t sample_size=120;
		char *sample_buf=new(PointerFreeGC) char[sample_size];
		pa_MD5Encode((const unsigned char *)password,
				(const unsigned char *)normal_salt, sample_buf, sample_size);
		String sample(sample_buf);
		r.write(sample);
	} else {
#ifdef HAVE_CRYPT
		const char* static_sample_buf=crypt(password, normal_salt);
		if(!static_sample_buf  // nothing generated
			|| !static_sample_buf[0] // generated nothing
			|| strncmp(static_sample_buf, normal_salt, prefix_size)!=0) // salt prefix not preserved
			throw Exception(PARSER_RUNTIME,
				0,
				"crypt on this platform does not support '%.*s' salt prefix", prefix_size, normal_salt);
		
		r.write(String(pa_strdup(static_sample_buf)));
#else
		throw Exception(PARSER_RUNTIME,
			0,
			"salt must start with '" PA_MD5PW_ID "'");
#endif
	}
}

static void _md5(Request& r, MethodParams& params) {
	const char *string=params.as_string(0, PARAMETER_MUST_BE_STRING).cstr_to_string_body_untaint(String::L_AS_IS, r.connection(false), &r.charsets).cstr();

	PA_MD5_CTX context;
	unsigned char digest[16];
	pa_MD5Init(&context);
	pa_MD5Update(&context, (const unsigned char*)string, strlen(string));
	pa_MD5Final(digest, &context);

	r.write(*new String(hex_string(digest, sizeof(digest), false)));
}


static void _sha1(Request& r, MethodParams& params) {
	const char *string = params.as_string(0, PARAMETER_MUST_BE_STRING).cstr_to_string_body_untaint(String::L_AS_IS, r.connection(false), &r.charsets).cstr();

	PA_SHA1_CTX c;
	unsigned char digest[20];
	pa_SHA1Reset (&c);
	pa_SHA1Input (&c, (const unsigned char*)string, strlen(string));
	pa_SHA1ReadDigest(digest, &c);

	r.write(*new String(hex_string(digest, sizeof(digest), false)));
}

String::C getData(Value& vdata, Request& r){
	if(const String* sdata=vdata.get_string()){
		String::Body body=sdata->cstr_to_string_body_untaint(String::L_AS_IS, r.connection(false), &r.charsets); // explode content, honor tainting changes
		return String::C(body.cstr(), body.length());
	} else {
		VFile *file=vdata.as_vfile();
		return String::C(file->value_ptr(),file->value_size());
	}
}

void memxor(char *dest, const char *src, size_t n){
	for (;n>0;n--) *dest++ ^= *src++;
}

#define IPAD 0x36
#define OPAD 0x5c

#define HMAC(key,keylen,init,update,final,blocklen,digestlen){			\
	unsigned char tempdigest[digestlen], keydigest[digestlen];		\
	/* Reduce the key's size, so that it becomes <= blocklen bytes. */	\
	if (keylen > blocklen){							\
		init(&c);							\
		update(&c,(const unsigned char*)key, keylen);			\
		final(keydigest, &c);						\
		key = (char *)keydigest;					\
		keylen = digestlen;						\
	}									\
	/* Compute TEMP from KEY and STRING. */					\
	char block[blocklen];							\
	memset (block, IPAD, blocklen);						\
	memxor (block, key, keylen);						\
	init(&c);								\
	update(&c, (const unsigned char*)block, blocklen);			\
	update(&c, (const unsigned char*)data.str, data.length);		\
	final(tempdigest, &c);							\
	/* Compute result from KEY and TEMP. */					\
	memset (block, OPAD, blocklen);						\
	memxor (block, key, keylen);						\
	init(&c);								\
	update(&c, (const unsigned char*)block, blocklen);			\
	update(&c, (const unsigned char*)tempdigest, digestlen);		\
}

enum Format { F_HEX, F_BASE64, F_FILE };

static Format as_format(const String& sformat) {
	if (sformat == "hex") return F_HEX;
	if (sformat == "base64" ) return F_BASE64;
	if (sformat == "file" ) return F_FILE;
	throw Exception(PARSER_RUNTIME, &sformat, "must be 'hex' or 'base64'");
}

static void write_digest(Request& r, const String::C& digest, Format format) {
	if(format == F_HEX){
		r.write(*new String(hex_string((unsigned char *)digest.str, digest.length, false)));
	}
	if(format == F_BASE64){
		r.write(*new String(pa_base64_encode(digest.str, digest.length, Base64Options(false /*no wrap*/))));
	}
	if(format == F_FILE){
		VFile& result=*new VFile;
		// the file keeps the pointer, and the digest is in the caller's stack
		result.set_binary(true, pa_strdup(digest.str, digest.length), digest.length);
		r.write(result);
	}
}

static void _digest(Request& r, MethodParams& params) {
	const String &smethod = params.as_string(0, PARAMETER_MUST_BE_STRING);

	String::C data=getData(params.as_no_junction(1, "parameter must be string or file"), r);

	enum Method { M_MD5, M_SHA1, M_SHA256, M_SHA512 } method;

	if (smethod == "md5") method = M_MD5;
	else if (smethod == "sha1" ) method = M_SHA1;
	else if (smethod == "sha256" ) method = M_SHA256;
	else if (smethod == "sha512" ) method = M_SHA512;
	else throw Exception(PARSER_RUNTIME, &smethod, "must be 'md5' or 'sha1' or 'sha256' or 'sha512'");

	const char *hmac=0;
	size_t hmac_len=0;

	Format format = F_HEX;

	if(params.count() == 3)
		if(HashStringValue* options=params.as_hash(2)) {
			int valid_options=0;
			if(Value* value=options->get("hmac")) {
				if(VFile* vfile=dynamic_cast<VFile *>(value)){
					hmac=(const char* )vfile->value_ptr();
					hmac_len=vfile->value_size();
				} else {
					hmac=value->as_string().cstr();
					hmac_len=strlen(hmac);
				}
				valid_options++;
			}
			if(Value* value=options->get("format")) {
				format = as_format(value->as_string());
				valid_options++;
			}
			if(valid_options!=options->count())
				throw Exception(PARSER_RUNTIME, 0, CALLED_WITH_INVALID_OPTION);
		}

	char str[SHA512_DIGEST_LENGTH]; // the longest digest
	String::C digest;

	if(method == M_MD5){
		PA_MD5_CTX c;
		if(hmac){
			HMAC(hmac, hmac_len, pa_MD5Init, pa_MD5Update, pa_MD5Final, 64, 16);
		} else {
			pa_MD5Init(&c);
			pa_MD5Update(&c, (const unsigned char*)data.str, data.length);
		}
		pa_MD5Final((unsigned char *)str, &c);
		digest = String::C(str, 16);
	}

	if(method == M_SHA1){
		PA_SHA1_CTX c;
		if(hmac){
			HMAC(hmac, hmac_len, pa_SHA1Reset, pa_SHA1Input, pa_SHA1ReadDigest, 64, 20);
		} else {
			pa_SHA1Reset(&c);
			pa_SHA1Input(&c, (const unsigned char*)data.str, data.length);
		}
		pa_SHA1ReadDigest(str, &c);
		digest = String::C(str, 20);
	}

	if(method == M_SHA256){
		SHA256_CTX c;
		if(hmac){
			HMAC(hmac, hmac_len, pa_SHA256_Init, pa_SHA256_Update, pa_SHA256_Final, 64, SHA256_DIGEST_LENGTH);
		} else {
			pa_SHA256_Init(&c);
			pa_SHA256_Update(&c, (const unsigned char*)data.str, data.length);
		}
		pa_SHA256_Final((unsigned char *)str, &c);
		digest = String::C(str, SHA256_DIGEST_LENGTH);
	}

	if(method == M_SHA512){
		SHA512_CTX c;
		if(hmac){
			HMAC(hmac, hmac_len, pa_SHA512_Init, pa_SHA512_Update, pa_SHA512_Final, 128, SHA512_DIGEST_LENGTH);
		} else {
			pa_SHA512_Init(&c);
			pa_SHA512_Update(&c, (const unsigned char*)data.str, data.length);
		}
		pa_SHA512_Final((unsigned char *)str, &c);
		digest = String::C(str, SHA512_DIGEST_LENGTH);
	}

	write_digest(r, digest, format);
}

static void _xxhash(Request& r, MethodParams& params) {
	const String &salgo = params.as_string(0, PARAMETER_MUST_BE_STRING);

	String::C data=getData(params.as_no_junction(1, "parameter must be string or file"), r);

	bool is_xxh64;

	if (salgo == "xxh32" || salgo == "32") is_xxh64 = false;
	else if (salgo == "xxh64" || salgo == "64") is_xxh64 = true;
	else throw Exception(PARSER_RUNTIME, &salgo, "must be 'xxh32' or 'xxh64'");

	Format format = F_HEX;

	if(params.count() == 3)
		if(HashStringValue* options=params.as_hash(2)) {
			int valid_options=0;
			if(Value* value=options->get("format")) {
				format = as_format(value->as_string());
				valid_options++;
			}
			if(valid_options!=options->count())
				throw Exception(PARSER_RUNTIME, 0, CALLED_WITH_INVALID_OPTION);
		}

	size_t size=is_xxh64 ? 8 : 4;
	uint64_t hash=is_xxh64 ? pa_xxh64(data.str, data.length, 0) : pa_xxh32(data.str, data.length, 0);

	// canonical form, as xxhsum prints it: the most significant byte first
	char str[8];
	for(size_t i=0; i<size; i++)
		str[i]=(char)(hash >> (8*(size-1-i)));

	write_digest(r, String::C(str, size), format);
}

static void _uuid(Request& r, MethodParams& params) {
	bool lower=false;
	bool solid=false;

	if (params.count() == 1)
		if (HashStringValue* options = params.as_hash(0)) {
			int valid_options = 0;
			if (Value* vlower = options->get("lower")) {
				lower = r.process(*vlower).as_bool();
				valid_options++;
			}
			if (Value* vsolid = options->get("solid")) {
				solid = r.process(*vsolid).as_bool();
				valid_options++;
			}
			if (valid_options != options->count())
				throw Exception(PARSER_RUNTIME, 0, CALLED_WITH_INVALID_OPTION);
		}
	
	r.write(*new String(get_uuid_cstr(lower, solid)));
}

static void _uuid7(Request& r, MethodParams& params) {
	bool lower=false;
	bool solid=false;

	if (params.count() == 1)
		if (HashStringValue* options = params.as_hash(0)) {
			int valid_options = 0;
			if (Value* vlower = options->get("lower")) {
				lower = r.process(*vlower).as_bool();
				valid_options++;
			}
			if (Value* vsolid = options->get("solid")) {
				solid = r.process(*vsolid).as_bool();
				valid_options++;
			}
			if (valid_options != options->count())
				throw Exception(PARSER_RUNTIME, 0, CALLED_WITH_INVALID_OPTION);
		}

	r.write(*new String(get_uuid7_cstr(lower, solid)));
}

static void _uid64(Request& r, MethodParams& params) {
	bool lower = false;

	if (params.count() == 1)
		if (HashStringValue* options = params.as_hash(0)) {
			int valid_options = 0;
			if (Value* vlower = options->get("lower")) {
				lower = r.process(*vlower).as_bool();
				valid_options++;
			}
			if (valid_options != options->count())
				throw Exception(PARSER_RUNTIME, 0, CALLED_WITH_INVALID_OPTION);
		}

	unsigned char id[64/8];
	random(&id, sizeof(id));

	r.write(*new String(hex_string(id, sizeof(id), !lower)));
}

static void _crc32(Request& r, MethodParams& params) {
	const char *string=params.as_string(0, PARAMETER_MUST_BE_STRING).cstr();
	r.write(*new VDouble((uint)pa_crc32(string, strlen(string))));
}

static const char* abc_hex = "0123456789ABCDEF";

static unsigned char hex_lookup[256] = {
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 0, 0, 0, 0, 0,
	 0,10,11,12,13,14,15, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0,10,11,12,13,14,15, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static unsigned char abc_256_lookup[256] = {};

inline unsigned char *init_abc_256() {
	if(!abc_256_lookup[255])
		for(int i=0; i<256; i++) abc_256_lookup[i] = (unsigned char)i;
	return abc_256_lookup;
}

// a digit is a byte, so a multibyte char can't be one
static const char* check_abc_ascii(Request& r, const char* abc, const char* name) {
	if(r.charsets.source().isUTF8())
		for(const char* c=abc; *c; c++)
			if((unsigned char)*c & 0x80)
				throw Exception(PARSER_RUNTIME, 0, "alphabet '%s' can not contain multibyte characters", name);
	return abc;
}

static void _convert(Request& r, MethodParams& params) {
	String::C data=getData(params.as_no_junction(0, "parameter must be string or file"), r);

	bool abc_mode = true;
	unsigned char abc_lookup[256];
	unsigned char *lookup;
	const char *abc_from;
	int base_from;

	if(params[1].is_string()) {
		abc_from = check_abc_ascii(r, params[1].get_string()->cstr(), "from");
		base_from = strlen(abc_from);
		if(base_from < 2)
			throw Exception(PARSER_RUNTIME, 0, "alphabet 'from' must contain at least 2 characters");
		lookup = abc_lookup;
		memset(abc_lookup,0,sizeof(abc_lookup));
		for(int i=0; i<base_from; i++) abc_lookup[(unsigned char)abc_from[i]] = (unsigned char)i;
	} else {
		base_from=params.as_int(1, "base 'from' must be integer or string", r);
		if(base_from < 2 || base_from > 16 && base_from != 256)
			throw Exception(PARSER_RUNTIME, 0, "base 'from' must be an integer from 2 to 16 or 256");
		if (base_from == 256) {
			abc_from = "";
			lookup = init_abc_256();
		} else {
			abc_mode = false;
			abc_from = abc_hex;
			lookup = hex_lookup;
		}
	}

	const char *abc_to;
	int base_to;

	if(params[2].is_string()) {
		abc_to=check_abc_ascii(r, params[2].get_string()->cstr(), "to");
		base_to=strlen(abc_to);
		if(base_to < 2)
			throw Exception(PARSER_RUNTIME, 0, "alphabet 'to' must contain at least 2 characters");
	} else {
		base_to=params.as_int(2, "base 'to' must be integer or string", r);
		if(base_to < 2 || base_to > 16 && base_to != 256)
			throw Exception(PARSER_RUNTIME, 0, "base 'to' must be an integer from 2 to 16 or 256");
		if (base_to == 256) {
			abc_to = (char *)init_abc_256();
		} else {
			abc_to = abc_hex;
		}
	}

	VFile* result_file = 0;

	if(params.count() == 4)
		if(HashStringValue* options=params.as_hash(3)) {
			int valid_options=0;
			if(Value* value=options->get("format")) {
				const String& sformat=value->as_string();
				if (sformat == "file" ) result_file = new VFile;
				else if (sformat != "string") throw Exception(PARSER_RUNTIME, &sformat, "must be 'string' or 'file'");
				valid_options++;
			}
			if(valid_options!=options->count())
				throw Exception(PARSER_RUNTIME, 0, CALLED_WITH_INVALID_OPTION);
		}

	bool negative=false;

	// converting digits to their numeric values

	unsigned char *src=(unsigned char *)pa_strdup(data.str, data.length);
	const unsigned char *src_end = src + data.length;

	unsigned char *c;

	if(abc_mode){

		for(c=src;c<src_end;c++) {
			unsigned char digit=lookup[*c];
			if(!digit && *c != (unsigned char)abc_from[0])
				throw Exception("number.format", 0, "'%c' is an invalid digit", *c);
			*c=digit;
		}

	} else {
		// numbers mode, allow whitespace and sign

		while(isspace(*src))
			src++;

		if(src[0]=='-') {
			negative=true;
			src++;
			if(!*src || isspace(*src))
				throw Exception("number.format", 0,  "'-' is an invalid number");
		} else if(src[0]=='+') {
			src++;
			if(!*src || isspace(*src))
				throw Exception("number.format", 0,  "'+' is an invalid number");
		}

		for(c=src;c<src_end;c++) {
			unsigned char digit=lookup[*c];
			if(!digit && *c != abc_from[0] || digit>=base_from) {
				for(unsigned char *s=c;s<src_end;s++)
					if(!isspace(*s))
						throw Exception("number.format", 0, "'%c' is an invalid digit", *s);
				src_end=c;
				break;
			}
			*c=digit;
		}

	}

	if(src==src_end) {
		if(result_file) {
			result_file->set_binary(true /*tainted*/, "", 0);
			r.write(*result_file);
		}
		return;
	}

	// core, using log since log2 is not present in FreeBSD < 8.X

	Array<char> remainders((size_t)round(data.length * log((double)base_from) / log((double)base_to)) + 1);

	do {
		int carry = 0;
		unsigned char *dst = src;
		for (c=src; c<src_end; c++) {
			carry = carry * base_from + *c;
			if (carry >= base_to) {
				*(dst++) = (unsigned char)(carry / base_to);
				carry %= base_to;
			} else if (dst > src) {
				*(dst++) = 0;
			}
		}
		src_end = dst;
		remainders += abc_to[carry];
	} while (src_end > src);

	// result processing

	size_t result_length = negative + remainders.count();
	char *result_str = (char *)pa_malloc_atomic(result_length+1);
	if(negative)
		result_str[0] = '-';
	for(size_t i=0; i<remainders.count(); i++)
		result_str[result_length - 1 - i] = remainders[i];
	result_str[result_length]='\0';

	if(result_file) {
		result_file->set_binary(true /*tainted*/, result_str, result_length);
		r.write(*result_file);
	} else {
		if(memchr(result_str, 0, result_length))
			throw Exception(PARSER_RUNTIME, 0, "Invalid \\x00 character found while converting to string. Convert to file instead.");

		fix_line_breaks(result_str, result_length);

		if(result_length)
			r.write(*new String(result_str, String::L_TAINTED));
	}
}

// constructor

MMath::MMath(): Methoded("math") {
	// ^FUNC(expr)	
#define ADDN(name, N) \
	add_native_method(#name, Method::CT_STATIC, _##name, N, N)
#define ADD1(name) ADDN(name, 1)

	ADD1(round);	ADD1(floor);	ADD1(ceiling);
	ADD1(trunc);	ADD1(frac);
	ADD1(abs);	ADD1(sign);
	ADD1(exp);
	ADD1(log);	ADD1(log10);
	ADD1(sin);	ADD1(asin);
	ADD1(cos);	ADD1(acos);
	ADD1(tan);	ADD1(atan);	ADDN(atan2, 2);
	ADD1(degrees);	ADD1(radians);
	ADD1(sqrt);
	ADD1(random);

	// ^math:pow(x;y)
	ADDN(pow, 2);

	// ^math:eq(a;b[;precision])
	add_native_method("eq", Method::CT_STATIC, _eq, 2, 3);

	// ^math:min(a;b[;c...])
	add_native_method("min", Method::CT_STATIC, _min, 2, 10000);

	// ^math:max(a;b[;c...])
	add_native_method("max", Method::CT_STATIC, _max, 2, 10000);

	// ^math:crypt[password;salt]
	ADDN(crypt, 2);

	// ^math:md5[string]
	ADD1(md5);

	// ^math:sha1[string]
	ADD1(sha1);
	
	// ^math:digest[method;string|file;options]
	add_native_method("digest", Method::CT_STATIC, _digest, 2, 3);

	// ^math:xxhash[method;string|file;options]
	add_native_method("xxhash", Method::CT_STATIC, _xxhash, 2, 3);
	
	// ^math:crc32[string]
	ADD1(crc32);

	// ^math:uuid[]
	// ^math:uuid[options hash]
	add_native_method("uuid", Method::CT_STATIC, _uuid, 0, 1);

	// ^math:uuid7[]
	// ^math:uuid7[options hash]
	add_native_method("uuid7", Method::CT_STATIC, _uuid7, 0, 1);

	// ^math:uid64[]
	// ^math:uid64[options hash]
	add_native_method("uid64", Method::CT_STATIC, _uid64, 0, 1);

	// ^math:convert[number|file](base-from)|[abc_from](base-to)|[abc_to][options]
	add_native_method("convert", Method::CT_STATIC, _convert, 3, 4);
}
