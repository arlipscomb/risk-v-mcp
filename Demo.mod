MODULE Demo;
  (* Try:  ./build/obc --run Demo.mod Fib 25        -> 75025
           ./build/obc --run Demo.mod ListSum 1000  -> 500500
           ./build/obc --run Demo.mod TreeHeight 200
           ./build/obc --run Demo.mod Area 0        -> 87  (circle r=5: 75, plus 3x4 rectangle: 12)
           ./build/obc --run Demo.mod Bad 0         -> trap 3 (failed type guard)
           ./build/obc --run Demo.mod Nil 0         -> trap 2 (NIL dereference) *)

  TYPE
    Node = POINTER TO NodeDesc;
    NodeDesc = RECORD v: INTEGER; next: Node END;

    Tree = POINTER TO TNode;
    TNode = RECORD key: INTEGER; left, right: Tree END;

    Shape = POINTER TO ShapeRec;
    ShapeRec = RECORD END;
    Circle = POINTER TO CircleRec;
    CircleRec = RECORD (ShapeRec) r: INTEGER END;
    Rect = POINTER TO RectRec;
    RectRec = RECORD (ShapeRec) w, h: INTEGER END;

  VAR head: Node; root: Tree; x: INTEGER;

  PROCEDURE Fib(n: INTEGER): INTEGER;
    VAR r: INTEGER;
  BEGIN
    IF n < 2 THEN r := n ELSE r := Fib(n - 1) + Fib(n - 2) END;
    RETURN r
  END Fib;

  PROCEDURE ListSum(n: INTEGER): INTEGER;
    VAR i, s: INTEGER; p: Node;
  BEGIN
    head := NIL;
    FOR i := 1 TO n DO NEW(p); p.v := i; p.next := head; head := p END;
    s := 0; p := head;
    WHILE p # NIL DO s := s + p.v; p := p.next END;
    RETURN s
  END ListSum;

  PROCEDURE Insert(VAR t: Tree; k: INTEGER);
  BEGIN
    IF t = NIL THEN NEW(t); t.key := k
    ELSIF k < t.key THEN Insert(t.left, k)
    ELSIF k > t.key THEN Insert(t.right, k)
    END
  END Insert;

  PROCEDURE Height(t: Tree): INTEGER;
    VAR a, b: INTEGER;
  BEGIN
    IF t = NIL THEN a := 0
    ELSE
      a := Height(t.left); b := Height(t.right);
      IF b > a THEN a := b END;
      INC(a)
    END;
    RETURN a
  END Height;

  PROCEDURE TreeHeight(n: INTEGER): INTEGER;
    VAR i: INTEGER;
  BEGIN
    root := NIL; x := 1;
    FOR i := 1 TO n DO
      x := (x * 1103515245 + 12345) MOD 2147483648;
      Insert(root, x DIV 65536 MOD 1000)
    END;
    RETURN Height(root)
  END TreeHeight;

  PROCEDURE AreaOf(s: Shape): INTEGER;
    VAR a: INTEGER;
  BEGIN
    CASE s OF
      Circle: a := 3 * s.r * s.r
    | Rect: a := s.w * s.h
    END;
    RETURN a
  END AreaOf;

  PROCEDURE Area(dummy: INTEGER): INTEGER;
    VAR c: Circle; r: Rect;
  BEGIN
    NEW(c); c.r := 5;          (* 3 * 5 * 5 = 75 *)
    NEW(r); r.w := 3; r.h := 4; (* 12 *)
    RETURN AreaOf(c) + AreaOf(r)   (* 87 *)
  END Area;

  PROCEDURE Bad(dummy: INTEGER): INTEGER;
    VAR s: Shape; r: Rect;
  BEGIN
    NEW(r); s := r;
    RETURN s(Circle).r
  END Bad;

  PROCEDURE Nil(dummy: INTEGER): INTEGER;
    VAR n: Node;
  BEGIN
    RETURN n.v
  END Nil;

END Demo.
