a = 3
b = 5
t = a < b
f = a > b
puts 1 if t && !f
puts 2 if f || t
puts 3 if !(t && f)
puts 4 if (a == 3) != (b == 3)
r = t && (a + 1 == b)
puts 5 if r
puts 6 if 1 && true
x = 5 || 7
puts x
puts (t and f) ? 1 : 0
puts (t or f) ? 1 : 0
