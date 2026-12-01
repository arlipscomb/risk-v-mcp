MODULE Files;
(* Whole-file conveniences on top of Kernel. Files are named by a string, as in Kernel. *)
IMPORT Kernel;

PROCEDURE Exists*(name: ARRAY OF CHAR): BOOLEAN;
  VAR info: Kernel.Info; r: INTEGER;
BEGIN
  r := Kernel.Stat(name, info);
  RETURN r >= 0
END Exists;

(* The size in bytes, or a negative Kernel error code. *)
PROCEDURE Size*(name: ARRAY OF CHAR): INTEGER;
  VAR info: Kernel.Info; r: INTEGER;
BEGIN
  r := Kernel.Stat(name, info);
  IF r >= 0 THEN r := info.size END;
  RETURN r
END Size;

(* Kernel.KindData, KindText or KindCode, or a negative Kernel error code. *)
PROCEDURE Kind*(name: ARRAY OF CHAR): INTEGER;
  VAR info: Kernel.Info; r: INTEGER;
BEGIN
  r := Kernel.Stat(name, info);
  IF r >= 0 THEN r := info.kindFlags MOD 4294967296 END;
  RETURN r
END Kind;

(* The Kernel.Flag... bits of a code file, or a negative Kernel error code. *)
PROCEDURE Flags*(name: ARRAY OF CHAR): INTEGER;
  VAR info: Kernel.Info; r: INTEGER;
BEGIN
  r := Kernel.Stat(name, info);
  IF r >= 0 THEN r := info.kindFlags DIV 4294967296 END;
  RETURN r
END Flags;

(* Read the whole file into buf (as much as fits); n is the number of bytes. A NUL follows
   them if there is room. FALSE if the file cannot be opened or read. *)
PROCEDURE ReadFile*(name: ARRAY OF CHAR; VAR buf: ARRAY OF CHAR; VAR n: INTEGER): BOOLEAN;
  VAR h, k, got: INTEGER; ok: BOOLEAN;
BEGIN
  n := 0;
  ok := FALSE;
  h := Kernel.Open(name, Kernel.OpenRead);
  IF h > 0 THEN
    ok := TRUE;
    REPEAT
      got := Kernel.Read(h, buf, n, LEN(buf) - n);
      IF got > 0 THEN n := n + got ELSIF got < 0 THEN ok := FALSE END
    UNTIL (got <= 0) OR (n >= LEN(buf));
    k := Kernel.Close(h)
  END;
  IF n < LEN(buf) THEN buf[n] := 0X END;
  RETURN ok
END ReadFile;

(* Replace the file by the first n bytes of buf (a new data file if there is none). *)
PROCEDURE WriteFile*(name: ARRAY OF CHAR; buf: ARRAY OF CHAR; n: INTEGER): BOOLEAN;
  VAR h, k, put, done: INTEGER; ok: BOOLEAN;
BEGIN
  ok := FALSE;
  IF (n >= 0) & (n <= LEN(buf)) THEN
    k := Kernel.Remove(name);
    h := Kernel.Open(name, Kernel.OpenWrite + Kernel.OpenCreate);
    IF h > 0 THEN
      done := 0;
      ok := TRUE;
      WHILE ok & (done < n) DO
        put := Kernel.Write(h, buf, done, n - done);
        IF put > 0 THEN done := done + put ELSE ok := FALSE END
      END;
      k := Kernel.Close(h)
    END
  END;
  RETURN ok
END WriteFile;

END Files.
