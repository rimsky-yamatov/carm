3.times { |i| puts i }
sum = 0
[1, 2, 3, 4].each { |x| sum += x }
puts sum
squares = [1, 2, 3].map { |x| x * x }
p squares
evens = (1..10).select { |x| x % 2 == 0 }
p evens
odds = (1..10).reject { |x| x % 2 == 0 }
p odds
total = (1..5).inject(0) { |acc, x| acc + x }
puts total
words = ["a", "bb", "ccc"]
words.each_with_index { |w, i| puts "#{i}:#{w}" }
lens = words.map { |w| w.length }
p lens
1.upto(3) { |i| print i, " " }
puts
3.downto(1) { |i| print i, " " }
puts
n = 0
loop do
  n += 1
  next if n == 2
  break if n > 4
  puts n
end
(1...4).each { |i| puts i * 10 }
names = ["x", "y"]
names.each do |nm|
  puts "hello #{nm}"
end
acc = []
5.times { |i| acc << i * 2 }
p acc
count = 0
[[1, 2], [3]].each { |row| row.each { |v| count += v } }
puts count
def twice
  yield 1
  yield 2
end
twice { |v| puts v * 100 }
def each_pair_sum(a)
  i = 0
  while i < a.length
    yield a[i], i
    i += 1
  end
end
each_pair_sum([5, 6, 7]) { |v, i| puts v + i }
def maybe
  if block_given?
    yield
  else
    "none"
  end
end
puts maybe
puts maybe { "given" }
def compute(x)
  r = yield x
  r + 1
end
puts compute(5) { |v| v * 3 }
x = 10
[1, 2].each { |x| puts x }
puts x
