MODULE In;
(* Text input from the console (handle 0): the kernel hands over one line at a time. *)
IMPORT Kernel, Strings, Reals;

(* Read a line into s without its end-of-line character. FALSE at end of file (Ctrl-D on an
   empty line). A line longer than s comes back in pieces. *)
PROCEDURE Line*(VAR s: ARRAY OF CHAR): BOOLEAN;
  VAR n: INTEGER; ok: BOOLEAN;
BEGIN
  n := 0;
  IF LEN(s) >= 2 THEN n := Kernel.Read(0, s, 0, LEN(s) - 1) END;
  ok := n > 0;
  IF ok THEN
    IF s[n - 1] = 0AX THEN DEC(n) END;
    s[n] := 0X
  ELSIF LEN(s) > 0 THEN
    s[0] := 0X
  END;
  RETURN ok
END Line;

(* Read a line holding one integer. FALSE at end of file or if the line is not a number. *)
PROCEDURE Int*(VAR x: INTEGER): BOOLEAN;
  VAR s: ARRAY 40 OF CHAR; ok: BOOLEAN;
BEGIN
  ok := Line(s);
  IF ok THEN ok := Strings.StrToInt(s, x) END;
  RETURN ok
END Int;

(* Read a line holding one real number (digits, a point, an exponent as in Oberon, or an
   integer). FALSE at end of file or if the line is not a number; x is then unchanged. *)
PROCEDURE Real*(VAR x: REAL): BOOLEAN;
  VAR s: ARRAY 64 OF CHAR; ok: BOOLEAN;
BEGIN
  ok := Line(s);
  IF ok THEN ok := Reals.Parse(s, x) END;
  RETURN ok
END Real;

END In.
