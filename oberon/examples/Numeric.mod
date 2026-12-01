MODULE Numeric;
(* Checks of REAL arithmetic, conversion to and from text, and the Math library, with known
   answers. Prints NUMERIC OK, or the numbers of the checks that failed. *)
IMPORT Out, Strings, Reals, Math;

VAR fails, n: INTEGER;
    zero, one, inf, nan, x, y, s: REAL;
    buf: ARRAY 64 OF CHAR;
    i: INTEGER;

PROCEDURE Check(ok: BOOLEAN);
BEGIN
  INC(n);
  IF ~ok THEN
    INC(fails);
    Out.String("check "); Out.Int(n, 0); Out.String(" failed"); Out.Ln
  END
END Check;

(* a is within a relative error tol of b *)
PROCEDURE Near(a, b, tol: REAL): BOOLEAN;
BEGIN
  RETURN ABS(a - b) <= tol * ABS(b)
END Near;

PROCEDURE Sci(x: REAL; digits: INTEGER; want: ARRAY OF CHAR): BOOLEAN;
BEGIN
  Reals.ToSci(x, digits, buf);
  RETURN Strings.Equal(buf, want)
END Sci;

PROCEDURE Fix(x: REAL; d: INTEGER; want: ARRAY OF CHAR): BOOLEAN;
BEGIN
  Reals.ToFixed(x, d, buf);
  RETURN Strings.Equal(buf, want)
END Fix;

PROCEDURE Parses(text: ARRAY OF CHAR; want: REAL): BOOLEAN;
  VAR v: REAL; ok: BOOLEAN;
BEGIN
  ok := Reals.Parse(text, v);
  RETURN ok & (v = want)
END Parses;

PROCEDURE Rejects(text: ARRAY OF CHAR): BOOLEAN;
  VAR v: REAL;
BEGIN
  RETURN ~Reals.Parse(text, v)
END Rejects;

BEGIN
  zero := 0.0; one := 1.0;
  inf := Math.inf; nan := Math.nan;
  (* arithmetic: the usual double results *)
  Check(Sci(0.1 + 0.2, 17, "3.0000000000000004E-01"));
  Check(Sci(one / 3.0, 17, "3.3333333333333331E-01"));
  Check(0.1 + 0.2 # 0.3);
  Check(Near(0.1 + 0.2, 0.3, 1.0E-15));
  x := 1.0E+16; Check(x + 1.0 = x);
  Check(FLOOR(2.5) = 2); Check(FLOOR(-2.5) = -3); Check(FLOOR(-0.5) = -1);
  Check(FLT(3) / FLT(4) = 0.75);
  Check(ABS(-2.5) = 2.5);
  (* IEEE: infinity and NaN, no traps *)
  Check(one / zero = inf); Check(-one / zero = -inf);
  Check(inf > 1.0E+308); Check(-inf < -1.0E+308);
  Check(inf + inf = inf); Check(inf - inf # inf - inf);
  x := zero / zero;
  Check(x # x); Check(~(x = x)); Check(~(x < 0.0)); Check(~(x > 0.0)); Check(~(x <= x)); Check(~(x >= x));
  Check(~(x < one) & ~(x > one) & ~(x = one) & (x # one));
  Check(Math.IsNaN(x)); Check(~Math.IsNaN(one)); Check(Math.IsInf(inf)); Check(Math.IsInf(-inf)); Check(~Math.IsInf(one));
  Check(-zero = zero);                 (* -0.0 equals 0.0 *)
  Check(one / (-zero) = -inf);         (* but it is not the same number *)
  (* printing, exactly *)
  Check(Sci(1.0E-300, 5, "1.0000E-300"));
  x := 4.9406564584124654E-324; Check(Sci(x, 3, "4.94E-324"));
  x := 1.7976931348623157E+308; Check(Sci(x, 17, "1.7976931348623157E+308"));
  Check(Sci(-123.456, 6, "-1.23456E+02"));
  Check(Sci(nan, 5, "NaN")); Check(Sci(inf, 5, "Inf")); Check(Sci(-inf, 5, "-Inf"));
  Check(Fix(2.5, 0, "2")); Check(Fix(3.5, 0, "4")); Check(Fix(0.5, 0, "0")); Check(Fix(0.125, 2, "0.12"));
  Check(Fix(-0.04, 1, "-0.0")); Check(Fix(1234.5678, 2, "1234.57")); Check(Fix(9.995, 2, "9.99"));
  Check(Fix(1.0E+22, 0, "10000000000000000000000"));
  (* reading *)
  Check(Parses("3.14159", 3.14159)); Check(Parses("-2.5E+3", -2500.0)); Check(Parses("  42  ", 42.0));
  Check(Parses("1e-5", 1.0E-5)); Check(Parses(".5", 0.5)); Check(Parses("0.1", 0.1));
  Check(Parses("123456789012345", 123456789012345.0)); Check(Parses("1E22", 1.0E+22));
  Check(Parses("0.30000000000000004", 0.1 + 0.2));
  Check(Rejects("")); Check(Rejects("abc")); Check(Rejects("1.2.3")); Check(Rejects("1E")); Check(Rejects("1 2"));
  (* Math *)
  Check(Math.sqrt(4.0) = 2.0); Check(Math.sqrt(2.25) = 1.5);
  Check(Near(Math.sqrt(2.0), 1.4142135623730951, 3.0E-16));
  Check(Near(Math.sqrt(4.9406564584124654E-324), 2.2227587494850775E-162, 3.0E-16));
  Check(Math.IsNaN(Math.sqrt(-1.0)));
  Check(Near(Math.exp(1.0), 2.718281828459045, 4.0E-16)); Check(Math.exp(0.0) = 1.0);
  Check(Math.exp(1000.0) = inf); Check(Math.exp(-1000.0) = 0.0);
  Check(Near(Math.ln(10.0), 2.302585092994046, 4.0E-16)); Check(Math.ln(1.0) = 0.0);
  Check(Math.ln(zero) = -inf); Check(Math.IsNaN(Math.ln(-1.0)));
  Check(Near(Math.sin(1.0), 0.8414709848078965, 5.0E-16)); Check(Near(Math.cos(1.0), 0.5403023058681398, 5.0E-16));
  Check(ABS(Math.sin(Math.pi)) < 2.0E-16); Check(ABS(Math.cos(Math.pi / 2.0)) < 2.0E-16);
  Check(Near(Math.arctan2(1.0, -1.0), 2.356194490192345, 4.0E-16));
  Check(Near(4.0 * Math.arctan(1.0), Math.pi, 4.0E-16));
  Check(Near(Math.exp(Math.ln(12345.678)), 12345.678, 1.0E-14));
  Check(Near(Math.sin(0.3) * Math.sin(0.3) + Math.cos(0.3) * Math.cos(0.3), 1.0, 1.0E-15));
  (* sums: harmonic series and e *)
  s := 0.0;
  FOR i := 1 TO 1000 DO s := s + 1.0 / FLT(i) END;
  Check(Near(s, 7.485470860550345, 1.0E-14));
  s := 1.0; y := 1.0;
  FOR i := 1 TO 20 DO y := y / FLT(i); s := s + y END;
  Check(Near(s, Math.e, 1.0E-15));
  IF fails = 0 THEN
    Out.String("NUMERIC OK ("); Out.Int(n, 0); Out.String(" checks)"); Out.Ln
  ELSE
    Out.String("NUMERIC FAILED: "); Out.Int(fails, 0); Out.String(" of "); Out.Int(n, 0); Out.Ln
  END;
  Out.String("pi = "); Out.Real(Math.pi, 17); Out.String("  e = "); Out.Real(Math.e, 17); Out.Ln;
  Out.String("sqrt(2) = "); Out.Fixed(Math.sqrt(2.0), 0, 15); Out.Ln
END Numeric.
