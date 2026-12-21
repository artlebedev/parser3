/** @file
	Parser: @b double parser class decl.

	Copyright (c) 2001-2026 Art. Lebedev Studio (https://www.artlebedev.com)
	Authors: Konstantin Morshnev <moko@design.ru>, Alexandr Petrosian <paf@design.ru>
*/

#ifndef PA_VDOUBLE_H
#define PA_VDOUBLE_H

#define IDENT_PA_VDOUBLE_H "$Id: pa_vdouble.h,v 1.85 2026/12/21 20:25:59 moko Exp $"

// includes

#include "classes.h"
#include "pa_common.h"
#include "pa_vstateless_object.h"

// defines

#define VDOUBLE_TYPE "double"

// externs

extern Methoded* double_class;

/// value of type 'double'. implemented with @c double
class VDouble: public VSimple_stateless_object {
public: // Value

	override const char* type() const { return VDOUBLE_TYPE; }
	override VStateless_class *get_class() { return double_class; }

	/// VDouble: true
	override bool is_evaluated_expr() const { return true; }
	/// VDouble: clone
	override Value& as_expr_result() { return *new VDouble(fdouble); }

	/// VDouble: fdouble
	override const String* get_string() {
		char local_buf[MAX_NUMBER];
		size_t length=pa_snprintf(local_buf, MAX_NUMBER, "%.15g", fdouble);
		return new String(pa_strdup(local_buf, length));
	}
	/// VDouble: fdouble
	override double as_double() const { return fdouble; }
	/// VDouble: fdouble
	override int as_int() const { return clip2int(trunc(fdouble)); }
	/// VDouble: fdouble
	override pa_wint as_wint() const { return clip2wint(trunc(fdouble)); }
	/// VDouble: 0 or !0
	override bool as_bool() const { return fdouble!=0; }
	/// VDouble: json-string
	override const String* get_json_string(Json_options&) { return get_string(); }

public: // usage

	VDouble(double adouble): fdouble(adouble == 0 ? 0 : adouble) {
		if(!pa_finite(adouble))
			throw Exception("number.format", 0, pa_isnan(adouble) ? "invalid number (double)" : "out of range (double)");
	}

	double get_double() const { return fdouble; }

	void inc(double increment) { fdouble=checked(fdouble+increment); }
	
	void mul(double k) { fdouble=checked(fdouble*k); }
	
	void div(double d) {
		if(d == 0)
			throw Exception("number.zerodivision", 0, "Division by zero");
		fdouble=checked(fdouble/d);
	}
	
	void mod(double d) {
		if(d == 0)
			throw Exception("number.zerodivision", 0, "Modulus by zero");
		fdouble=checked(fmod(fdouble, d));
	}

private:

	static double checked(double result) {
		if(!pa_finite(result))
			throw Exception("number.format", 0, "out of range (double)");
		return result == 0 ? 0 : result; // -0 as in the constructor
	}

	double fdouble;

};

/// a numeric literal: an immutable number written in the parser code
class VDoubleLiteral: public VDouble {
public:
	VDoubleLiteral(double adouble): VDouble(adouble) {}
	override bool is_numeric_literal() const { return true; }
};

/// a class constant: an immutable number, it is never a parameter to be replaced by a copy
class VDoubleConstant: public VDoubleLiteral {
public:
	VDoubleConstant(double adouble): VDoubleLiteral(adouble) {}
};

/// where a literal can be changed, it is copied
inline Value& copy_literal(Value& value) {
	return value.is_numeric_literal() ? *new VDouble(value.as_double()) : value;
}

#endif
