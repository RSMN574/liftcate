# standard Python 3 forms that lpy supports
from dataclasses import dataclass, field
from typing import List, Optional

def f(x):
    try:
        return x * 2
    finally:
        print("finally ran")
print(f(21))

def g():
    for i in range(5):
        try:
            if i == 1: continue
            if i == 3: break
            print("body", i)
        finally:
            print("fin", i)
    return "done"
print(g())

def h():
    try:
        raise ValueError("bad")
    except ValueError as e:
        return "caught " + str(e)
    finally:
        print("cleanup")
print(h())

class Ctx:
    def __init__(self, name): self.name = name
    def __enter__(self):
        print("enter", self.name); return self
    def __exit__(self, t, v, tb):
        print("exit", self.name, t, v)
        return t == "KeyError"
with Ctx("a") as c:
    print("inside", c.name)
with Ctx("b"):
    raise KeyError("k")
print("after suppressed")
try:
    with Ctx("c"):
        raise ValueError("v")
except ValueError as e:
    print("propagated", e)
def wr():
    with Ctx("d"):
        return 5
print(wr())

with open("/tmp/py3.txt", "w") as fh:
    fh.write("hi\n")
with open("/tmp/py3.txt") as fh:
    print(fh.read().strip())

name = "lpy"; n = 3.14159
print(f"{name!r} {name!s} {n:.2f} {name=} {n=:.1f} {{x}}")

@dataclass
class Point:
    x: int
    y: int = 0
    tags: List[str] = field(default_factory=list)
    label: Optional[str] = None

p = Point(1)
q = Point(1, 0)
print(p, p == q, p == Point(2))
p.tags.append("a")
print(p.tags, q.tags)

@dataclass
class P3(Point):
    z: int = 9
    def __post_init__(self):
        self.s = self.x + self.z
print(P3(1, 2), P3(1).s)

count: int = 5
total: float
print(count)
