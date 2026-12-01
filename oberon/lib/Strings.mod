MODULE Strings;
(* Strings are NUL-terminated CHAR arrays. A string that fills its array without a NUL ends
   at the end of the array. Nothing here writes outside an array: results are cut to fit,
   and are always NUL-terminated (if the array has room for a NUL at all). *)

CONST
  MaxInt = 9223372036854775807;

(* The number of characters before the NUL. *)
PROCEDURE Length*(s: ARRAY OF CHAR): INTEGER;
  VAR n: INTEGER;
BEGIN
  n := 0;
  WHILE (n < LEN(s)) & (s[n] # 0X) DO INC(n) END;
  RETURN n
END Length;

(* dst := src, cut to fit. *)
PROCEDURE Copy*(src: ARRAY OF CHAR; VAR dst: ARRAY OF CHAR);
  VAR i: INTEGER;
BEGIN
  IF LEN(dst) > 0 THEN
    i := 0;
    WHILE (i < LEN(src)) & (i < LEN(dst) - 1) & (src[i] # 0X) DO
      dst[i] := src[i];
      INC(i)
    END;
    dst[i] := 0X
  END
END Copy;

(* dst := dst + src, cut to fit. *)
PROCEDURE Append*(src: ARRAY OF CHAR; VAR dst: ARRAY OF CHAR);
  VAR i, j: INTEGER;
BEGIN
  i := Length(dst);
  IF i < LEN(dst) THEN
    j := 0;
    WHILE (j < LEN(src)) & (src[j] # 0X) & (i < LEN(dst) - 1) DO
      dst[i] := src[j];
      INC(i);
      INC(j)
    END;
    dst[i] := 0X
  END
END Append;

(* -1, 0 or 1 as a is before, equal to or after b (by character code). *)
PROCEDURE Compare*(a, b: ARRAY OF CHAR): INTEGER;
  VAR i, x, y, r: INTEGER; done: BOOLEAN;
BEGIN
  i := 0;
  r := 0;
  done := FALSE;
  WHILE ~done DO
    IF i < LEN(a) THEN x := ORD(a[i]) ELSE x := 0 END;
    IF i < LEN(b) THEN y := ORD(b[i]) ELSE y := 0 END;
    IF x # y THEN
      IF x < y THEN r := -1 ELSE r := 1 END;
      done := TRUE
    ELSIF x = 0 THEN
      done := TRUE
    ELSE
      INC(i)
    END
  END;
  RETURN r
END Compare;

PROCEDURE Equal*(a, b: ARRAY OF CHAR): BOOLEAN;
BEGIN
  RETURN Compare(a, b) = 0
END Equal;

(* The index of the first occurrence of pat in s, or -1. *)
PROCEDURE Pos*(pat, s: ARRAY OF CHAR): INTEGER;
  VAR i, j, n, m, r: INTEGER;
BEGIN
  n := Length(s);
  m := Length(pat);
  r := -1;
  i := 0;
  WHILE (r < 0) & (i + m <= n) DO
    j := 0;
    WHILE (j < m) & (s[i + j] = pat[j]) DO INC(j) END;
    IF j = m THEN r := i ELSE INC(i) END
  END;
  RETURN r
END Pos;

(* The decimal text of x, cut to fit. *)
PROCEDURE IntToStr*(x: INTEGER; VAR s: ARRAY OF CHAR);
  VAR digits: ARRAY 24 OF CHAR; n, i, r, q: INTEGER; neg: BOOLEAN;
BEGIN
  neg := x < 0;
  IF neg THEN
    (* MOD and DIV round down, so for a negative x the last digit of -x is 10 - r (or 0)
       and the rest is -(x DIV 10 + 1); that avoids negating the smallest INTEGER. *)
    r := x MOD 10;
    q := x DIV 10;
    IF r # 0 THEN
      INC(q);
      r := 10 - r
    END;
    q := -q
  ELSE
    r := x MOD 10;
    q := x DIV 10
  END;
  digits[0] := CHR(48 + r);
  n := 1;
  WHILE q > 0 DO
    digits[n] := CHR(48 + q MOD 10);
    q := q DIV 10;
    INC(n)
  END;
  IF LEN(s) > 0 THEN
    i := 0;
    IF neg & (LEN(s) > 1) THEN
      s[0] := 2DX;
      i := 1
    END;
    WHILE (n > 0) & (i < LEN(s) - 1) DO
      DEC(n);
      s[i] := digits[n];
      INC(i)
    END;
    s[i] := 0X
  END
END IntToStr;

(* Read a decimal integer, with optional sign and spaces around it. FALSE (and x unchanged)
   if there is anything else, no digits, or the number does not fit. *)
PROCEDURE StrToInt*(s: ARRAY OF CHAR; VAR x: INTEGER): BOOLEAN;
  VAR i, v, d: INTEGER; neg, ok: BOOLEAN;
BEGIN
  i := 0;
  v := 0;
  neg := FALSE;
  ok := TRUE;
  WHILE (i < LEN(s)) & (s[i] = 20X) DO INC(i) END;
  IF (i < LEN(s)) & ((s[i] = 2DX) OR (s[i] = 2BX)) THEN
    neg := s[i] = 2DX;
    INC(i)
  END;
  IF (i >= LEN(s)) OR (s[i] < 30X) OR (s[i] > 39X) THEN ok := FALSE END;
  WHILE ok & (i < LEN(s)) & (s[i] >= 30X) & (s[i] <= 39X) DO
    d := ORD(s[i]) - 48;
    IF v > (MaxInt - d) DIV 10 THEN
      ok := FALSE
    ELSE
      v := v * 10 + d;
      INC(i)
    END
  END;
  IF ok THEN
    WHILE (i < LEN(s)) & (s[i] = 20X) DO INC(i) END;
    ok := (i >= LEN(s)) OR (s[i] = 0X)
  END;
  IF ok THEN
    IF neg THEN x := -v ELSE x := v END
  END;
  RETURN ok
END StrToInt;

END Strings.
