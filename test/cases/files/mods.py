from enum import Enum, auto
import io, sys, os, itertools, datetime
from abc import ABC, abstractmethod
class Color(Enum):
    RED = 1
    GREEN = auto()
    BLUE = auto()
    def hot(self): return self is Color.RED
print(Color.RED, repr(Color.GREEN), Color.BLUE.value, Color(2), Color['RED'].name, list(Color), len(Color), Color.RED.hot(), Color.RED == Color.RED, Color.RED != Color.GREEN)
match Color.GREEN:
    case Color.RED: print("red")
    case Color.GREEN: print("green")
class Shape(ABC):
    @abstractmethod
    def area(self): ...
class Sq(Shape):
    def __init__(s, a): s.a = a
    def area(self): return self.a ** 2
print(Sq(3).area(), isinstance(Sq(1), Shape))
s = io.StringIO()
s.write("line1\n"); print("line2", file=s) if False else s.write("line2\n")
s.seek(0); print(s.readline().strip(), s.read().strip(), repr(s.getvalue()))
sys.stdout.write("to stdout\n")
print(os.environ.get("USER"), "HOME" in os.environ)
print(list(itertools.islice(itertools.count(10, 5), 3)), list(itertools.takewhile(lambda x: x < 3, itertools.cycle([1, 2, 3]))), list(itertools.repeat("a", 2)), list(itertools.chain("ab", [1])), [(k, list(g)) for k, g in itertools.groupby("aabc")], list(itertools.pairwise([1, 2, 3])))
d = datetime.datetime(2026, 12, 18, 18, 30, 5)
print(d, d.isoformat(), d.weekday(), d.strftime("%Y/%m/%d %H:%M"), d + datetime.timedelta(days=1, hours=6), (datetime.datetime(2026, 12, 25) - d))
print(datetime.date(2026, 1, 1), type(datetime.datetime.now()).__name__, "{:,}".format(1234567), f"{1234.5:,.1f}", "{:e}".format(12345.6), "{:.2e}".format(0.00123), "ß".casefold())
