def each_twice(a)
  a.each { |x| yield x }
  a.each { |x| yield x * 10 }
end
each_twice([1, 2]) { |v| puts v }

def find_first_even(a)
  a.each do |x|
    return x if x % 2 == 0
  end
  -1
end
puts find_first_even([1, 3, 6, 8])
puts find_first_even([1, 3])

total = 0
[1, 2, 3, 4, 5].each do |x|
  next if x == 2
  break if x == 5
  total += x
end
puts total

counter = 0
inc = 3.times { counter += 1 }
puts counter
puts inc

def with_index_sum(a)
  s = 0
  a.each_with_index { |v, i| s += v * i }
  s
end
puts with_index_sum([10, 20, 30])

joined = ["a", "b", "c"].inject("") { |acc, s| acc + s + "-" }
puts joined

nested = (1..3).map { |i| (1..i).map { |j| i * j } }
p nested

def apply_n(n)
  i = 0
  while i < n
    yield i
    i += 1
  end
end
res = []
apply_n(4) { |i| res << i * i }
p res
apply_n(3) { |i| apply_n(2) { |j| print i, j, " " } }
puts

x = 5
y = [1, 2, 3].map { |x| x + 1 }
puts x
p y

words = %w[apple banana cherry]
long = words.select { |w| w.length > 5 }
p long
upper_lens = words.map { |w| "#{w}:#{w.length}" }
p upper_lens

sum = 0
(1..100).each { |i| sum += i if i % 3 == 0 }
puts sum

def fib_each(n)
  a = 0
  b = 1
  n.times do
    yield a
    t = a + b
    a = b
    b = t
  end
end
fibs = []
fib_each(10) { |f| fibs << f }
p fibs
big = []
2000.times { |i| big << "row #{i}" }
puts big.length
puts big.map { |s| s.length }.inject(0) { |a, b| a + b }
