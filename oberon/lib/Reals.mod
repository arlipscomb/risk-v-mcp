MODULE Reals;
(* Conversion between REAL and text. Printing is exact: the digits of the double are worked
   out in full (a little decimal arithmetic on base 10^9 limbs) and then rounded, so what
   comes out is what printf gives, ties to even included. Reading is correctly rounded for
   up to 15 significant digits and a decimal exponent within 22; beyond that it can be off
   by an ulp or two. No REAL arithmetic runs when the module is loaded: a job that only
   prints integers never switches the floating point unit on. *)
IMPORT Strings;

CONST
  Base = 1000000000;

VAR
  ten: ARRAY 23 OF REAL; (* 10^0 .. 10^22, all exact *)
  inf: REAL;
  ready: BOOLEAN;

PROCEDURE Init;
  VAR i: INTEGER; big: REAL;
BEGIN
  IF ~ready THEN
    ten[0] := 1.0;
    FOR i := 1 TO 22 DO ten[i] := ten[i - 1] * 10.0 END;
    big := 1.0E+300;
    inf := big * big;
    ready := TRUE
  END
END Init;

(* a := a * f, a being n limbs, least significant first. f is at most 1.3E+9. *)
PROCEDURE MulSmall(VAR a: ARRAY OF INTEGER; VAR n: INTEGER; f: INTEGER);
  VAR i, c, v: INTEGER;
BEGIN
  c := 0;
  FOR i := 0 TO n - 1 DO
    v := a[i] * f + c;
    a[i] := v MOD Base;
    c := v DIV Base
  END;
  WHILE c > 0 DO
    a[n] := c MOD Base;
    c := c DIV Base;
    INC(n)
  END
END MulSmall;

(* x is finite and > 0. dig[0 .. len-1] are all the decimal digits of x, exactly, and e is the
   decimal exponent of dig[0]: x = dig[0].dig[1]dig[2]... * 10^e. *)
PROCEDURE Digits(x: REAL; VAR dig: ARRAY OF CHAR; VAR len, e: INTEGER);
  VAR a: ARRAY 100 OF INTEGER;
      n, b, m, k, r, f, i, j, v: INTEGER; y: REAL;
BEGIN
  y := x;
  UNPK(y, b);          (* x = y * 2^b with 1 <= y < 2 *)
  PACK(y, 52);
  m := FLOOR(y);       (* x = m * 2^(b-52), m below 2^53 *)
  b := b - 52;
  WHILE (b < 0) & (m MOD 2 = 0) DO m := m DIV 2; INC(b) END;
  a[0] := m MOD Base;
  a[1] := m DIV Base MOD Base;
  a[2] := m DIV Base DIV Base;
  n := 3;
  WHILE (n > 1) & (a[n - 1] = 0) DO DEC(n) END;
  k := 0;
  IF b > 0 THEN
    WHILE b >= 30 DO MulSmall(a, n, 1073741824); b := b - 30 END;
    IF b > 0 THEN MulSmall(a, n, LSL(1, b)) END
  ELSIF b < 0 THEN
    (* m / 2^s = m * 5^s / 10^s *)
    k := b;
    r := -b;
    WHILE r >= 13 DO MulSmall(a, n, 1220703125); r := r - 13 END;
    f := 1;
    WHILE r > 0 DO f := f * 5; DEC(r) END;
    IF f > 1 THEN MulSmall(a, n, f) END
  END;
  len := 0;
  v := a[n - 1];
  j := 1;
  WHILE j * 10 <= v DO j := j * 10 END;
  WHILE j > 0 DO
    dig[len] := CHR(48 + v DIV j);
    INC(len);
    v := v MOD j;
    j := j DIV 10
  END;
  FOR i := n - 2 TO 0 BY -1 DO
    v := a[i];
    j := 100000000;
    WHILE j > 0 DO
      dig[len] := CHR(48 + v DIV j);
      INC(len);
      v := v MOD j;
      j := j DIV 10
    END
  END;
  e := len - 1 + k
END Digits;

(* Keep the first `keep` digits (keep >= 1), rounded to nearest, ties to even, padding with
   zeros if there are fewer. e grows by one if the rounding carries out of the first digit. *)
PROCEDURE Round(VAR dig: ARRAY OF CHAR; VAR len, e: INTEGER; keep: INTEGER);
  VAR up: BOOLEAN; i, d: INTEGER;
BEGIN
  IF len <= keep THEN
    WHILE len < keep DO dig[len] := CHR(48); INC(len) END
  ELSE
    d := ORD(dig[keep]) - 48;
    IF d > 5 THEN
      up := TRUE
    ELSIF d < 5 THEN
      up := FALSE
    ELSE
      up := FALSE;
      i := keep + 1;
      WHILE (i < len) & ~up DO
        IF ORD(dig[i]) # 48 THEN up := TRUE END;
        INC(i)
      END;
      IF ~up THEN up := ODD(ORD(dig[keep - 1]) - 48) END
    END;
    len := keep;
    IF up THEN
      i := keep - 1;
      WHILE (i >= 0) & (ORD(dig[i]) = 57) DO dig[i] := CHR(48); DEC(i) END;
      IF i >= 0 THEN
        dig[i] := CHR(ORD(dig[i]) + 1)
      ELSE
        dig[0] := CHR(49);
        INC(e)
      END
    END
  END
END Round;

PROCEDURE Put(VAR s: ARRAY OF CHAR; VAR p: INTEGER; c: CHAR);
BEGIN
  IF p < LEN(s) - 1 THEN s[p] := c; INC(p) END
END Put;

PROCEDURE Negative(x: REAL): BOOLEAN;
BEGIN
  RETURN (x < 0.0) OR ((x = 0.0) & (1.0 / x < 0.0))
END Negative;

(* NaN and the infinities as text; FALSE for an ordinary number. *)
PROCEDURE Special(x: REAL; VAR s: ARRAY OF CHAR): BOOLEAN;
  VAR special: BOOLEAN;
BEGIN
  special := TRUE;
  IF x # x THEN
    Strings.Copy("NaN", s)
  ELSIF x = inf THEN
    Strings.Copy("Inf", s)
  ELSIF x = -inf THEN
    Strings.Copy("-Inf", s)
  ELSE
    special := FALSE
  END;
  RETURN special
END Special;

(* x in scientific form with n significant digits (1 to 40): -d.dddE+XX *)
PROCEDURE ToSci*(x: REAL; n: INTEGER; VAR s: ARRAY OF CHAR);
  VAR dig: ARRAY 912 OF CHAR; len, e, i, p, ex: INTEGER; a: REAL;
BEGIN
  Init;
  IF n < 1 THEN n := 1 ELSIF n > 40 THEN n := 40 END;
  IF ~Special(x, s) THEN
    a := ABS(x);
    IF a = 0.0 THEN len := 0; e := 0 ELSE Digits(a, dig, len, e) END;
    Round(dig, len, e, n);
    p := 0;
    IF Negative(x) THEN Put(s, p, "-") END;
    Put(s, p, dig[0]);
    IF n > 1 THEN
      Put(s, p, ".");
      FOR i := 1 TO n - 1 DO Put(s, p, dig[i]) END
    END;
    Put(s, p, "E");
    IF e < 0 THEN Put(s, p, "-"); ex := -e ELSE Put(s, p, "+"); ex := e END;
    IF ex >= 100 THEN Put(s, p, CHR(48 + ex DIV 100)) END;
    Put(s, p, CHR(48 + ex DIV 10 MOD 10));
    Put(s, p, CHR(48 + ex MOD 10));
    IF LEN(s) > 0 THEN s[p] := 0X END
  END
END ToSci;

PROCEDURE DigitAt(VAR dig: ARRAY OF CHAR; len, e, q: INTEGER): CHAR;
  VAR i: INTEGER; c: CHAR;
BEGIN
  i := e - q;
  IF (i >= 0) & (i < len) THEN c := dig[i] ELSE c := CHR(48) END;
  RETURN c
END DigitAt;

(* x with d decimals (0 to 60), rounded: -ddd.ddd *)
PROCEDURE ToFixed*(x: REAL; d: INTEGER; VAR s: ARRAY OF CHAR);
  VAR dig: ARRAY 912 OF CHAR; len, e, i, p, q, keep, sh, top: INTEGER; a: REAL;
BEGIN
  Init;
  IF d < 0 THEN d := 0 ELSIF d > 60 THEN d := 60 END;
  IF ~Special(x, s) THEN
    a := ABS(x);
    IF a = 0.0 THEN len := 0; e := 0 ELSE Digits(a, dig, len, e) END;
    IF len > 0 THEN
      keep := e + 1 + d;
      IF keep < 0 THEN
        len := 0; e := 0               (* far below the last place: zero *)
      ELSE
        IF keep = 0 THEN                 (* the first digit is just past the last place *)
          FOR i := len - 1 TO 0 BY -1 DO dig[i + 1] := dig[i] END;
          dig[0] := CHR(48);
          INC(len); INC(e); keep := 1
        END;
        Round(dig, len, e, keep)
      END
    END;
    p := 0;
    IF Negative(x) THEN Put(s, p, "-") END;
    top := e;
    IF top < 0 THEN top := 0 END;
    FOR q := top TO 0 BY -1 DO Put(s, p, DigitAt(dig, len, e, q)) END;
    IF d > 0 THEN
      Put(s, p, ".");
      FOR q := -1 TO -d BY -1 DO Put(s, p, DigitAt(dig, len, e, q)) END
    END;
    IF LEN(s) > 0 THEN s[p] := 0X END
  END
END ToFixed;

(* One digit of a number being read. D holds up to 18 significant digits, ex is the decimal
   exponent that goes with them, dropped counts integer digits that did not fit. *)
PROCEDURE AddDigit(c: INTEGER; fraction: BOOLEAN; VAR D, nd, dropped, ex: INTEGER);
BEGIN
  IF (nd = 0) & (c = 0) THEN
    IF fraction THEN DEC(ex) END
  ELSIF nd < 18 THEN
    D := D * 10 + c;
    INC(nd);
    IF fraction THEN DEC(ex) END
  ELSIF ~fraction THEN
    INC(dropped)
  END
END AddDigit;

PROCEDURE IsDigit(VAR s: ARRAY OF CHAR; i: INTEGER): BOOLEAN;
BEGIN
  RETURN (i < LEN(s)) & (ORD(s[i]) >= 48) & (ORD(s[i]) <= 57)
END IsDigit;

(* Read  [+|-] digits [. digits] [E|e [+|-] digits]  with optional spaces around it.
   FALSE (and x unchanged) if s is anything else. *)
PROCEDURE Parse*(s: ARRAY OF CHAR; VAR x: REAL): BOOLEAN;
  VAR i, nd, dropped, ex, expl, k: INTEGER; D: INTEGER;
      neg, ok, any, eneg: BOOLEAN; r: REAL;
BEGIN
  Init;
  ok := TRUE;
  i := 0;
  WHILE (i < LEN(s)) & (ORD(s[i]) = 32) DO INC(i) END;
  neg := FALSE;
  IF (i < LEN(s)) & ((ORD(s[i]) = 45) OR (ORD(s[i]) = 43)) THEN
    neg := ORD(s[i]) = 45;
    INC(i)
  END;
  D := 0; nd := 0; dropped := 0; ex := 0; any := FALSE;
  WHILE IsDigit(s, i) DO
    AddDigit(ORD(s[i]) - 48, FALSE, D, nd, dropped, ex);
    INC(i);
    any := TRUE
  END;
  IF (i < LEN(s)) & (ORD(s[i]) = 46) THEN
    INC(i);
    WHILE IsDigit(s, i) DO
      AddDigit(ORD(s[i]) - 48, TRUE, D, nd, dropped, ex);
      INC(i);
      any := TRUE
    END
  END;
  expl := 0;
  IF ~any THEN
    ok := FALSE
  ELSE
    IF (i < LEN(s)) & ((ORD(s[i]) = 69) OR (ORD(s[i]) = 101)) THEN
      INC(i);
      eneg := FALSE;
      IF (i < LEN(s)) & ((ORD(s[i]) = 45) OR (ORD(s[i]) = 43)) THEN
        eneg := ORD(s[i]) = 45;
        INC(i)
      END;
      IF ~IsDigit(s, i) THEN ok := FALSE END;
      WHILE IsDigit(s, i) DO
        IF expl < 100000 THEN expl := expl * 10 + ORD(s[i]) - 48 END;
        INC(i)
      END;
      IF eneg THEN expl := -expl END
    END;
    WHILE (i < LEN(s)) & (ORD(s[i]) = 32) DO INC(i) END;
    IF (i < LEN(s)) & (ORD(s[i]) # 0) THEN ok := FALSE END
  END;
  IF ok THEN
    k := ex + dropped + expl;
    IF D = 0 THEN
      r := 0.0
    ELSE
      r := FLT(D);
      WHILE (k > 22) & (r # inf) DO r := r * ten[22]; k := k - 22 END;
      IF k > 22 THEN k := 22 END;
      IF k > 0 THEN r := r * ten[k] END;
      WHILE (k < -22) & (r > 0.0) DO r := r / ten[22]; k := k + 22 END;
      IF k < -22 THEN k := -22 END;
      IF k < 0 THEN r := r / ten[-k] END
    END;
    IF neg THEN r := -r END;
    x := r
  END;
  RETURN ok
END Parse;

END Reals.
