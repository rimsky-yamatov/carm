# The expected output is written by hand for Ruby 3.4 and later (Hash#inspect changed in 3.4).
h = {name: "Ruby", "lang" => 1, 3 => [1, 2]}
p h
puts h.inspect
puts "#{h}"
p({})
p({a: {b: 1}})
p({"a b": 1})
p :"x y"
p [:a, :b]
p({1 => nil, nil => 2})
counts = Hash.new(0)
["a", "b", "a"].each { |w| counts[w] += 1 }
p counts
groups = {}
[1, 2, 3, 4, 5].each { |n| (groups[n % 2] ||= []) << n }
p groups
