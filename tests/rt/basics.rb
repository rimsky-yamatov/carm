s = "Hello"
s << ", "
s << "World"
puts s
puts s.length
puts "日本語".length
name = "Ruby"
puts "Hello, #{name}! 1+2=#{1 + 2}"
a = [1, 2, 3]
a << 4
a[1] = 20
puts a.length
puts a[1]
puts a[-1]
p a
p "q\"uote\n"
puts [1, [2, 3]]
puts "ab" + "cd"
puts "ab" * 3
puts "ab" == "ab"
puts a.first
x = a[0] + a[2]
puts x
b = []
i = 0
while i < 5
  b << i * i
  i += 1
end
p b
p nil
puts nil
puts true
