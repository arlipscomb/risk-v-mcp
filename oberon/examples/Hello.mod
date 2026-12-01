MODULE Hello;
(* A first Oberon program for the OS: asks for a name and greets it. *)
IMPORT Out, In;

VAR name: ARRAY 40 OF CHAR; ok: BOOLEAN;

BEGIN
  Out.String("What is your name? ");
  ok := In.Line(name);
  IF ok THEN
    Out.String("Hello, ");
    Out.String(name);
    Out.Char("!")
  ELSE
    Out.String("Hello, nobody")
  END;
  Out.Ln
END Hello.
