MODULE Math;
(* Elementary functions on REAL (a 64-bit double), written in Oberon with ordinary
   arithmetic. The results are within a few units of the last place; sqrt is within one.
   NaN and infinity are handled as IEEE would: sqrt and ln of a negative number, and sin and
   cos of anything at or above 1.0E+6 in size (or of a NaN or infinity), give NaN. *)

CONST
  pi* = 3.14159265358979323846;
  e* = 2.71828182845904523536;
  pio2 = 1.57079632679489661923;
  sqrt2 = 1.41421356237309504880;
  (* ln 2 in two parts, the first with trailing zero bits so that k * ln2hi is exact *)
  ln2hi = 0.693147180369123816490;
  ln2lo = 1.90821492927058770002E-10;
  (* pi/2 in four parts of 33 bits each (the last one the rest), for exact reduction *)
  p1 = 1.57079632673412561417;
  p2 = 6.07710050630396597660E-11;
  p3 = 2.02226624871116645580E-21;
  p3t = 8.47842766036889956997E-32;

VAR
  inf*, nan*: REAL;

(* The square root, by Newton's method on the mantissa. *)
PROCEDURE sqrt*(x: REAL): REAL;
  VAR m, y: REAL; k, i: INTEGER;
BEGIN
  IF (x # x) OR (x = 0.0) OR (x = inf) THEN
    y := x
  ELSIF x < 0.0 THEN
    y := nan
  ELSE
    m := x;
    UNPK(m, k);                       (* x = m * 2^k, 1 <= m < 2 *)
    IF ODD(k) THEN m := m * 2.0; DEC(k) END;
    y := 1.0 + (m - 1.0) * 0.3333;   (* m is now in [1, 4): about 5% off at worst *)
    FOR i := 1 TO 7 DO y := 0.5 * (y + m / y) END;
    PACK(y, k DIV 2)
  END;
  RETURN y
END sqrt;

(* e to the power x *)
PROCEDURE exp*(x: REAL): REAL;
  VAR y, r, p, fk: REAL; k, i: INTEGER;
BEGIN
  IF x # x THEN
    y := x
  ELSIF x > 709.782712893384 THEN
    y := inf
  ELSIF x < -745.2 THEN
    y := 0.0
  ELSE
    k := FLOOR(x * 1.44269504088896340736 + 0.5);
    fk := FLT(k);
    r := (x - fk * ln2hi) - fk * ln2lo;     (* x = k ln 2 + r, |r| <= 0.35 *)
    p := 1.0;
    FOR i := 21 TO 1 BY -1 DO p := 1.0 + p * (r / FLT(i)) END;
    PACK(p, k);
    y := p
  END;
  RETURN y
END exp;

(* the natural logarithm *)
PROCEDURE ln*(x: REAL): REAL;
  VAR y, m, f, s, s2, t, fk: REAL; k, j: INTEGER;
BEGIN
  IF (x # x) OR (x < 0.0) THEN
    y := nan
  ELSIF x = 0.0 THEN
    y := -inf
  ELSIF x = inf THEN
    y := inf
  ELSE
    m := x;
    UNPK(m, k);
    IF m > sqrt2 THEN m := m * 0.5; INC(k) END;   (* x = m * 2^k, 0.707 < m < 1.415 *)
    f := m - 1.0;
    s := f / (2.0 + f);
    s2 := s * s;
    t := 1.0 / 29.0;                               (* ln m = 2 s (1 + s^2/3 + s^4/5 + ...) *)
    FOR j := 13 TO 0 BY -1 DO t := t * s2 + 1.0 / FLT(2 * j + 1) END;
    fk := FLT(k);
    y := fk * ln2hi + (fk * ln2lo + 2.0 * s * t)
  END;
  RETURN y
END ln;

(* x = n * pi/2 + r with |r| about pi/4 or less; the result is n MOD 4. *)
PROCEDURE Reduce(x: REAL; VAR r: REAL): INTEGER;
  VAR n: INTEGER; fn: REAL;
BEGIN
  n := FLOOR(x * 0.636619772367581343076 + 0.5);
  fn := FLT(n);
  r := x - fn * p1;
  r := r - fn * p2;
  r := r - fn * p3;
  r := r - fn * p3t;
  RETURN n MOD 4
END Reduce;

PROCEDURE SinPoly(r: REAL): REAL;
  VAR r2, p: REAL; i: INTEGER;
BEGIN
  r2 := r * r;
  p := 1.0;
  FOR i := 13 TO 1 BY -1 DO p := 1.0 - p * r2 / FLT(2 * i * (2 * i + 1)) END;
  RETURN r * p
END SinPoly;

PROCEDURE CosPoly(r: REAL): REAL;
  VAR r2, p: REAL; i: INTEGER;
BEGIN
  r2 := r * r;
  p := 1.0;
  FOR i := 14 TO 1 BY -1 DO p := 1.0 - p * r2 / FLT((2 * i - 1) * (2 * i)) END;
  RETURN p
END CosPoly;

PROCEDURE sin*(x: REAL): REAL;
  VAR r, y: REAL; q: INTEGER;
BEGIN
  IF ABS(x) < 1.0E+6 THEN
    q := Reduce(x, r);
    IF q = 0 THEN y := SinPoly(r)
    ELSIF q = 1 THEN y := CosPoly(r)
    ELSIF q = 2 THEN y := -SinPoly(r)
    ELSE y := -CosPoly(r)
    END
  ELSE
    y := nan
  END;
  RETURN y
END sin;

PROCEDURE cos*(x: REAL): REAL;
  VAR r, y: REAL; q: INTEGER;
BEGIN
  IF ABS(x) < 1.0E+6 THEN
    q := Reduce(x, r);
    IF q = 0 THEN y := CosPoly(r)
    ELSIF q = 1 THEN y := -SinPoly(r)
    ELSIF q = 2 THEN y := -CosPoly(r)
    ELSE y := SinPoly(r)
    END
  ELSE
    y := nan
  END;
  RETURN y
END cos;

(* the arc tangent, between -pi/2 and pi/2 *)
PROCEDURE arctan*(x: REAL): REAL;
  VAR a, a2, t, y: REAL; j: INTEGER; inv: BOOLEAN;
BEGIN
  IF (x # x) OR (x = 0.0) THEN
    y := x
  ELSIF ABS(x) = inf THEN
    IF x < 0.0 THEN y := -pio2 ELSE y := pio2 END
  ELSE
    a := ABS(x);
    inv := a > 1.0;
    IF inv THEN a := 1.0 / a END;
    a := a / (1.0 + sqrt(1.0 + a * a));            (* atan a = 2 atan (a / (1 + sqrt(1 + a^2))) *)
    a := a / (1.0 + sqrt(1.0 + a * a));            (* now a <= 0.2 *)
    a2 := a * a;
    t := 0.0;
    FOR j := 14 TO 0 BY -1 DO
      IF ODD(j) THEN t := a2 * t - 1.0 / FLT(2 * j + 1) ELSE t := a2 * t + 1.0 / FLT(2 * j + 1) END
    END;
    y := 4.0 * a * t;
    IF inv THEN y := pio2 - y END;
    IF x < 0.0 THEN y := -y END
  END;
  RETURN y
END arctan;

(* the angle of the point (x, y), between -pi and pi *)
PROCEDURE arctan2*(y, x: REAL): REAL;
  VAR r: REAL;
BEGIN
  IF (y # y) OR (x # x) THEN
    r := nan
  ELSIF x > 0.0 THEN
    r := arctan(y / x)
  ELSIF x < 0.0 THEN
    IF y >= 0.0 THEN r := arctan(y / x) + pi ELSE r := arctan(y / x) - pi END
  ELSIF y > 0.0 THEN
    r := pio2
  ELSIF y < 0.0 THEN
    r := -pio2
  ELSE
    r := 0.0
  END;
  RETURN r
END arctan2;

PROCEDURE IsNaN*(x: REAL): BOOLEAN;
BEGIN
  RETURN x # x
END IsNaN;

PROCEDURE IsInf*(x: REAL): BOOLEAN;
BEGIN
  RETURN (x = inf) OR (x = -inf)
END IsInf;

PROCEDURE Init;
  VAR big: REAL;
BEGIN
  big := 1.0E+300;
  inf := big * big;
  nan := inf - inf
END Init;

BEGIN
  Init
END Math.
