/* Compile without builtins so each precision exercises the target archive. */
#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <math.h>
#include <stdio.h>

#define CHECK(expr) do { if (!(expr)) { puts("failed: " #expr); return 1; } } while (0)

struct unary_case {
  const char *name;
  double (*d)(double);
  float (*f)(float);
  long double (*l)(long double);
  long double input;
  long double expected;
};

#define UNARY(fn, x, y) { #fn, fn, fn##f, fn##l, x, y }
static const struct unary_case cases[] = {
  UNARY(sin, 0.5, 0.47942553860420300027L),
  UNARY(cos, 0.5, 0.87758256189037271612L),
  UNARY(tan, 0.5, 0.54630248984379051326L),
  UNARY(asin, 0.5, 0.52359877559829887308L),
  UNARY(acos, 0.5, 1.04719755119659774615L),
  UNARY(atan, 1, 0.78539816339744830962L),
  UNARY(sinh, 1, 1.17520119364380145688L),
  UNARY(cosh, 1, 1.54308063481524377848L),
  UNARY(tanh, 1, 0.76159415595576488812L),
  UNARY(asinh, 1, 0.88137358701954302523L),
  UNARY(acosh, 2, 1.31695789692481670863L),
  UNARY(atanh, 0.5, 0.54930614433405484570L),
  UNARY(exp, 1, 2.71828182845904523536L),
  UNARY(log, 2, 0.69314718055994530942L),
  UNARY(log10, 100, 2),
  UNARY(log2, 8, 3),
  UNARY(exp2, 4, 16),
  UNARY(expm1, 1, 1.71828182845904523536L),
  UNARY(log1p, 1, 0.69314718055994530942L),
  UNARY(sqrt, 2, 1.41421356237309504880L),
  UNARY(cbrt, -8, -2),
  UNARY(ceil, -1.25, -1),
  UNARY(floor, -1.25, -2),
  UNARY(trunc, -1.75, -1),
  UNARY(round, -1.5, -2),
  UNARY(rint, 2.5, 2),
  UNARY(logb, 10, 3),
  UNARY(erf, 1, 0.84270079294971486934L),
  UNARY(erfc, 1, 0.15729920705028513066L),
  UNARY(tgamma, 5, 24),
  UNARY(lgamma, 4, 1.79175946922805500081L),
};

static int close_to(long double value, long double expected, long double eps) {
  return fabsl(value - expected) <= 8 * eps * (1 + fabsl(expected));
}

static int check_values(void) {
  for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
    const struct unary_case *c = &cases[i];
    if (!close_to(c->f(c->input), c->expected, FLT_EPSILON) ||
        !close_to(c->d(c->input), c->expected, DBL_EPSILON) ||
        !close_to(c->l(c->input), c->expected, LDBL_EPSILON)) {
      puts(c->name);
      return 1;
    }
  }
  return 0;
}

#define CHECK_VARIANTS(fn, args, expected) \
  do { CHECK(fn args == (expected)); CHECK(fn##f args == (expected)); \
       CHECK(fn##l args == (expected)); } while (0)

int main(void) {
  CHECK(fesetenv(FE_DFL_ENV) == 0);
  CHECK(check_values() == 0);
  CHECK_VARIANTS(atan2, (0, 1), 0);
  CHECK_VARIANTS(pow, (3, 4), 81);
  CHECK_VARIANTS(hypot, (3, 4), 5);
  CHECK_VARIANTS(lround, (2.5), 3);
  CHECK_VARIANTS(llround, (-2.5), -3);
  CHECK_VARIANTS(fmod, (7, 4), 3);
  CHECK_VARIANTS(remainder, (7, 4), -1);
  int quotient = 0;
  CHECK(remquo(7, 4, &quotient) == -1 && (quotient & 7) == 2);
  CHECK(remquof(7, 4, &quotient) == -1 && (quotient & 7) == 2);
  CHECK(remquol(-7, 4, &quotient) == 1 && quotient < 0);
  CHECK(remquol(7, 4, &quotient) == -1);
  CHECK((quotient & 7) == 2);
  CHECK_VARIANTS(scalbn, (1.25, 3), 10);
  CHECK_VARIANTS(copysign, (1, -0.0), -1);
  CHECK(nextafterf(1, 2) - 1 == FLT_EPSILON);
  CHECK(nextafter(1, 2) - 1 == DBL_EPSILON);
  CHECK(nextafterl(1, 2) - 1 == LDBL_EPSILON);
  CHECK(log1pl(0x1p-70L) == 0x1p-70L);
  CHECK(sqrtl(0x1p2000L) == 0x1p1000L);

  int exponent;
  long double integral;
  CHECK(frexpl(0x1p-16445L, &exponent) == 0.5L && exponent == -16444);
  CHECK(ldexpl(0.5L, exponent) == 0x1p-16445L);
  CHECK(modfl(-3.25L, &integral) == -0.25L && integral == -3);
  CHECK(signbit(round(-0.0)));
  CHECK(isfinite(1.0) && isnan(NAN) && isinf(INFINITY));

  fenv_t saved;
  CHECK(fegetenv(&saved) == 0);
  CHECK(fesetround(FE_DOWNWARD) == 0 && fegetround() == FE_DOWNWARD);
  CHECK_VARIANTS(rint, (-1.25), -2);
  CHECK(fesetround(FE_UPWARD) == 0);
  CHECK_VARIANTS(rint, (-1.25), -1);
  CHECK(fesetenv(&saved) == 0 && fegetround() == FE_TONEAREST);
  CHECK(math_errhandling == MATH_ERREXCEPT);
  errno = EBUSY;
  CHECK(feclearexcept(FE_ALL_EXCEPT) == 0);
  CHECK(isnan(sqrt(-1.0)) && fetestexcept(FE_INVALID));
  CHECK(isinf(log(0.0)) && fetestexcept(FE_DIVBYZERO));
  CHECK(isinf(exp(1000)) && fetestexcept(FE_OVERFLOW));
  CHECK(exp(-1000) == 0 && fetestexcept(FE_UNDERFLOW));
  CHECK(errno == EBUSY);
  CHECK(fesetenv(&saved) == 0);
  puts("LIBM_OK");
  return 0;
}
