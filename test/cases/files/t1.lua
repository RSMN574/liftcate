-- basics
local x, y = 10, 3
print(x + y, x - y, x * y, x / y, x // y, x % y, 2 ^ 10)
print("a" .. "b" .. 1 .. 2.5, #"hello", not nil, nil == false)
local function fact(n) if n <= 1 then return 1 end return n * fact(n - 1) end
print(fact(10))
local t = {10, 20, 30, name = "box", [5] = 50}
print(#t, t[1], t.name, t[5], t.missing)
t[#t + 1] = 40
for i, v in ipairs(t) do io.write(i, "=", v, " ") end
print()
local keys = {}
for k in pairs({a = 1, b = 2, c = 3}) do keys[#keys + 1] = k end
table.sort(keys)
print(table.concat(keys, ","))
local function mm(a, b) return a + b, a - b end
local s, d = mm(7, 2)
print(s, d, mm(1, 1))
print(select("#", 1, 2, 3), select(2, "a", "b", "c"))
local function va(...) local n = select("#", ...); return n, ... end
print(va(4, 5, 6))
for i = 10, 1, -3 do io.write(i, " ") end
print()
local i = 0
repeat i = i + 1 until i >= 5
print(i)
while true do i = i + 1; if i > 8 then break end end
print(i)
print(string.format("%5.2f|%d|%s|%x", 3.14159, 42, "hi", 255))
print(("hello"):upper(), string.rep("ab", 3, "-"), ("abc"):sub(2), ("abcdef"):sub(-3, -2))
print(string.find("hello world", "wor"), string.find("hello", "l+"))
print(string.match("key=value", "(%w+)=(%w+)"))
print(string.gsub("hello world", "o", "0"))
for w in string.gmatch("one two three", "%a+") do io.write(w, ";") end
print()
local Account = {}
Account.__index = Account
function Account.new(b) local self = setmetatable({}, Account); self.balance = b; return self end
function Account:deposit(v) self.balance = self.balance + v end
local acc = Account.new(100)
acc:deposit(50)
print(acc.balance)
local ok, err = pcall(function() error("boom") end)
print(ok, err)
local counter = 0
local function inc() counter = counter + 1 end
inc(); inc()
print(counter)
g = 5
local function setg() g = g * 2 end
setg()
print(g, type(g), type("s"), type({}), type(print), type(nil))
print(tostring(1.5), tonumber("42") + 1, tonumber("0x10"), math.floor(3.7), math.max(1, 9, 3))
local a = nil
print(a or "default", false and 1, 1 and 2, nil and 1)
for i = 1, 3 do
  if i == 2 then goto continue end
  io.write(i, " ")
  ::continue::
end
print()
local mt = setmetatable({}, {__tostring = function() return "custom" end})
print(tostring(mt))
