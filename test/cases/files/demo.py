import json, math
class Point:
    def __init__(self, x, y):
        self.x, self.y = x, y
    def dist(self):
        return math.sqrt(self.x ** 2 + self.y ** 2)
p = Point(3, 4)
print("dist", p.dist())
sq = [i * i for i in range(6) if i % 2 == 0]
print("squares", sq)
d = {"a": 1, "b": [1, 2]}
print(json.dumps(d))
def gen(n):
    for i in range(n):
        yield i * 10
print(list(gen(3)))
try:
    1 / 0
except ZeroDivisionError as e:
    print("caught", e)
print("-".join(["x", "y"]).upper(), "%05.1f" % 3.14159, "{:>4}|".format(7))
