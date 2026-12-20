scores = {"ann" => 90, "bob" => 72, "cy" => 85}
scores.each { |name, s| puts "#{name}: #{s}" }
scores.each_pair do |name, s|
  puts name.upcase if s > 80
end
puts scores.map { |k, v| v }.sum
best = scores.max_by { |k, v| v }
puts best[0]
puts scores.select { |k, v| v > 80 }.keys.length
puts scores.count { |k, v| v >= 85 }
puts scores.any? { |k, v| v < 75 }
puts scores.all? { |k, v| v > 80 }
sorted = scores.sort_by { |k, v| -v }
puts sorted[0][0]
puts sorted.map { |pair| pair[0] }.join(",")
words = ["apple", "avocado", "banana", "blueberry", "cherry"]
g = words.group_by { |w| w[0] }
puts g.keys.length
puts g["b"].length
puts words.find { |w| w.length > 6 }
puts words.count { |w| w.include?("e") }
puts words.sum { |w| w.length }
puts words.min_by { |w| w.length }
puts words.each_with_object([]) { |w, acc| acc << w.upcase }.length
h = words.each_with_object({}) { |w, acc| acc[w] = w.length }
puts h["banana"]
puts words.sort_by { |w| w.length }.first
nums = [4, 8, 15, 16, 23, 42]
puts nums.select { |x| x.even? }.length
puts nums.sort.reverse.first
puts nums.min
puts nums.max
puts nums.sum
puts nums.take(2).sum
puts nums.any? { |x| x > 40 }
puts nums.all? { |x| x > 3 }
puts nums.find { |x| x > 10 }
puts nums.inject(0) { |a, b| a + b }
pairs = [[1, 2], [3, 4]]
pairs.each { |a, b| puts a + b }
puts pairs.map { |a, b| a * b }.sum
total = 0
(1..4).each { |i| total += i ** 2 }
puts total
puts (1..10).select { |i| i % 3 == 0 }.length
puts (1..5).reduce(1) { |a, b| a * b }
m = {a: 1, b: 2}
m.each { |k, v| puts "#{k}=#{v}" }
puts m.to_a.length
puts m.merge({c: 3}).size
puts m.fetch(:a)
puts m.fetch(:z, 0)
puts m.delete(:a)
puts m.size
puts [1, [2, [3]]].flatten.length
puts [1, 2, 2, 3, 3, 3].uniq.length
puts ["x", "y"].join("-")
puts "a,b,c".split(",").length
puts "  hi  ".strip
puts "hello".reverse
puts "hello world".start_with?("hello")
puts "Hello".downcase
puts 17.gcd(5)
puts -5.abs
puts 5.between?(1, 10)
