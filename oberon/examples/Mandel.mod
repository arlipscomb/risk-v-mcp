MODULE Mandel;
(* The Mandelbrot set as text, and the total of all the iteration counts as a checksum. *)
IMPORT Out;

CONST W = 64; H = 24; MaxIter = 200;

VAR px, py, it, total, idx: INTEGER;
    cr, ci, zr, zi, t: REAL;
    shade: ARRAY 11 OF CHAR;

BEGIN
  shade := " .,:;ox%#@";
  total := 0;
  FOR py := 0 TO H - 1 DO
    FOR px := 0 TO W - 1 DO
      cr := -2.2 + 3.2 * FLT(px) / FLT(W);
      ci := -1.2 + 2.4 * FLT(py) / FLT(H - 1);
      zr := 0.0; zi := 0.0; it := 0;
      WHILE (it < MaxIter) & (zr * zr + zi * zi <= 4.0) DO
        t := zr * zr - zi * zi + cr;
        zi := 2.0 * zr * zi + ci;
        zr := t;
        INC(it)
      END;
      total := total + it;
      IF it >= MaxIter THEN idx := 9 ELSE idx := it DIV 3 MOD 9 END;
      Out.Char(shade[idx])
    END;
    Out.Ln
  END;
  Out.String("checksum "); Out.Int(total, 0); Out.Ln
END Mandel.
