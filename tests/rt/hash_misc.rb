h = {name: "Ruby", "lang" => 1, 3 => [1, 2]}
puts h[:name]
puts h["lang"]
p h[3]
p h[:missing]
h[:age] = 30
h[:age] += 1
puts h[:age]
puts h.size
puts h.key?(:name)
puts h.keys.length
p h.keys
p h.values
counts = Hash.new(0)
["a", "b", "a", "c", "a"].each { |w| counts[w] += 1 }
puts counts["a"]
groups = {}
[1, 2, 3, 4, 5].each { |n| (groups[n % 2] ||= []) << n }
p :sym
p :"with space"
puts :abc
puts :abc.to_s
puts "x".to_sym == :x
puts 2 ** 10
puts (1..5).to_a.sum
p (1..3).to_a
puts [3, 1, 2].sort.first
p [3, 1, 2].sort.reverse
puts "hello world".split.map { |w| w.capitalize }.join(" ")
puts "abc".upcase
puts [1, 2, 3].include?(2)
puts "hello".include?("ell")
puts 5.is_a?(Integer)
puts "a".is_a?(String)
puts nil.nil?
puts 10.to_s(2)
x = nil
puts x.nil?
puts h.size
puts counts.size
puts groups.size
