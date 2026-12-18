from dataclasses import dataclass
@dataclass
class Point:
    x: int
    y: int
def where(p):
    match p:
        case Point(0, 0): return "origin"
        case Point(x=0, y=y): return f"on y at {y}"
        case Point(x, 0): return f"on x at {x}"
        case Point(): return "somewhere"
        case _: return "not a point"
for p in [Point(0, 0), Point(0, 5), Point(3, 0), Point(1, 1), 7]: print(where(p))
def cmd(c):
    match c.split():
        case ["go", ("north" | "south") as d]: return "go " + d
        case ["take", *items] if items: return "take " + ",".join(items)
        case ["quit" | "exit"]: return "bye"
        case [first, *_, last]: return f"{first}..{last}"
        case []: return "empty"
        case _: return "?"
for c in ["go north", "go west", "take a b", "take", "exit", "x y z", ""]: print(repr(c), cmd(c))
match {"type": "led", "pin": 2, "on": True}:
    case {"type": "led", "pin": int(p)}: print("led on pin", p)
match -1:
    case -1: print("minus one")
match = 3
print(match)
