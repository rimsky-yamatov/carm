x = 1
puts x
x = true
puts x
x = "now a string"
puts x
x = [1, 2]
p x
n = 0
a = [5, 6, 7]
i = 0
while i < a.length
  n += a[i]
  i += 1
end
puts n
def pick(flag, v)
  r = 0
  r = v if flag
  r
end
puts pick(true, "yes")
puts pick(false, "yes")
