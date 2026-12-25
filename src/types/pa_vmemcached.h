/** @file
	Parser: memcached class decls.

	Copyright (c) 2001-2026 Art. Lebedev Studio (https://www.artlebedev.com)
	Authors:
		Ivan Poluyanov <ivan-poluyanov@yandex.ru>
		Artem Stepanov <timofei1394@thesecure.in>
*/

#ifndef PA_VMEMCACHED_H
#define PA_VMEMCACHED_H

#define IDENT_PA_VMEMCACHED_H "$Id: pa_vmemcached.h,v 1.15 2026/12/25 16:49:09 moko Exp $"

#include "classes.h"
#include "pa_vstateless_object.h"
#include "pa_pool.h"

#include "pa_memcached.h"

// defines
#define VMEMCACHED_TYPE "memcached"

// externs
extern Methoded *memcached_class;

class VMemcached: public VStateless_object, Pooled {
public:
	override const char* type() const { return VMEMCACHED_TYPE; }
	override VStateless_class *get_class() { return memcached_class; }
	override bool as_bool() const { return true; }

	override Value* get_element(const String& aname);
	override const VJunction* put_element(const String& aname, Value* avalue);

public: // usage
	VMemcached(Pool& apool): Pooled(apool), fm(0), fttl(0), fbinary_protocol(false) {}

	/// called by the request pool at the end of the request
	override ~VMemcached(){
		if(fm)
			f_memcached_free(fm);
	}

	void open(const String& options_string, time_t attl, bool connect, bool abinary_protocol);
	void open_parse(const String& connect_string, time_t attl);
	
	bool add(const String& aname, Value* avalue);
	void remove(const String& aname);
	void flush(time_t attl=0);
	void quit();
	Value &mget(ArrayString &akeys);

private:
	void check_key(const String& akey);

	memcached_st* fm;
	time_t fttl;
	bool fbinary_protocol;

};

#endif

