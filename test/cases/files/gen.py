def count(n):
    i = 0
    while True:
        yield i
        i += n
c = count(2)
print(next(c), next(c), next(c))
def take(g, k):
    for x in g:
        if k <= 0: return
        k -= 1
        yield x
print(list(take(count(3), 4)))
def inner():
    yield 1
    yield 2
    return 9
def outer():
    yield 0
    yield from inner()
    yield from []
    yield from [3, 4]
    yield 5
print(list(outer()), sum(outer()))
def fin():
    try:
        yield 1
        yield 2
    finally:
        print("gen finally")
for v in fin(): print("v", v)
def boom():
    yield 1
    raise ValueError("in gen")
try:
    for v in boom(): print("b", v)
except ValueError as e:
    print("caught", e)
class Tree:
    def __init__(s, items): s.items = items
    def __iter__(s):
        for i in s.items:
            yield i * 10
print(list(Tree([1, 2])), sorted(Tree([3, 1])), max(Tree([5, 2])))
g = (x * x for x in range(4))
print(next(iter(g)), list(zip("ab", count(1))), dict(enumerate(take(count(5), 2))))
e = inner(); print(list(e), list(e), type(e).__name__)
it = iter([1]); print(next(it), next(it, "end"))
try:
    next(e)
except StopIteration:
    print("stop")
def fib():
    a, b = 0, 1
    while True:
        yield a
        a, b = b, a + b
for i, f in enumerate(fib()):
    if i == 10: break
print("fib10", f)
