MODULE Out;
(* Text output to the console (handle 0 of the job). *)
IMPORT Kernel, Strings, Reals;

VAR ignore: INTEGER;

PROCEDURE Char*(c: CHAR);
BEGIN
  ignore := Kernel.PutChar(ORD(c))
END Char;

PROCEDURE Ln*;
BEGIN
  ignore := Kernel.PutChar(10)
END Ln;

PROCEDURE String*(s: ARRAY OF CHAR);
  VAR n, k: INTEGER;
BEGIN
  n := Strings.Length(s);
  IF n > 0 THEN
    k := Kernel.Write(0, s, 0, n);
    IF k < 0 THEN k := n END;
    WHILE k < n DO (* a short write: the rest, a character at a time *)
      ignore := Kernel.PutChar(ORD(s[k]));
      INC(k)
    END
  END
END String;

(* x in decimal, padded with spaces on the left to at least w characters. *)
PROCEDURE Int*(x, w: INTEGER);
  VAR buf: ARRAY 24 OF CHAR; n: INTEGER;
BEGIN
  Strings.IntToStr(x, buf);
  n := Strings.Length(buf);
  WHILE w > n DO
    Char(20X);
    DEC(w)
  END;
  String(buf)
END Int;

(* x as 16 hexadecimal digits. *)
PROCEDURE Hex*(x: INTEGER);
  VAR i, d: INTEGER;
BEGIN
  FOR i := 15 TO 0 BY -1 DO
    d := ASR(x, 4 * i) MOD 16;
    IF d < 10 THEN Char(CHR(48 + d)) ELSE Char(CHR(55 + d)) END
  END
END Hex;

(* x in scientific form with n significant digits (1 to 40): -d.dddE+XX, or NaN, Inf, -Inf. *)
PROCEDURE Real*(x: REAL; n: INTEGER);
  VAR buf: ARRAY 64 OF CHAR;
BEGIN
  Reals.ToSci(x, n, buf);
  String(buf)
END Real;

(* x with d decimals (0 to 60), padded with spaces on the left to at least w characters. *)
PROCEDURE Fixed*(x: REAL; w, d: INTEGER);
  VAR buf: ARRAY 400 OF CHAR; n: INTEGER;
BEGIN
  Reals.ToFixed(x, d, buf);
  n := Strings.Length(buf);
  WHILE w > n DO
    Char(20X);
    DEC(w)
  END;
  String(buf)
END Fixed;

PROCEDURE Bool*(b: BOOLEAN);
BEGIN
  IF b THEN String("TRUE") ELSE String("FALSE") END
END Bool;

END Out.
