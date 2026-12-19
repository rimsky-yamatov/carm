def twice(x)
  x + x
end

def greet(name)
  "Hello, #{name}!"
end

def sum(a)
  s = 0
  i = 0
  while i < a.length
    s += a[i]
    i += 1
  end
  s
end

def repeat(s, n)
  r = ""
  while n > 0
    r << s
    n -= 1
  end
  r
end

puts twice(21)
puts twice("ab")
puts twice([1, 2])
puts greet("carm")
puts greet(42)
puts sum([1, 2, 3, 4])
puts repeat("xy", 3)
puts repeat("-", 10)
words = ["apple", "banana", "cherry"]
i = 0
while i < words.length
  puts "#{i}: #{words[i]} (#{words[i].length})"
  i += 1
end
m = [[1, 2], [3, 4]]
puts m[1][0]
m[0][1] = 99
p m
puts "abc" < "abd"
puts "b" > "a"
t = "x"
t += "y"
t += "z"
puts t
