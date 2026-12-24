module Greet
  def greet
    "hello #{name}"
  end
end

module Loud
  include Greet
  def greet
    super + "!"
  end
end

class Person
  include Loud
  attr_reader :name
  def initialize(name)
    @name = name
  end
end

a = Person.new("ann")
puts a.greet
p a.is_a?(Greet)
p a.is_a?(Comparable)

class Ver
  include Comparable
  attr_reader :n
  def initialize(n)
    @n = n
  end
  def <=>(o)
    n <=> o.n
  end
  def to_s
    "v#{n}"
  end
end

one = Ver.new(1)
two = Ver.new(2)
three = Ver.new(3)
p(one < two)
p(one > two)
p(two <= two)
p(one >= three)
p one == Ver.new(1)
p two.between?(one, three)
puts three.clamp(one, two)
puts [three, one, two].sort.join(",")
puts [three, one, two].max

class Bag
  include Enumerable
  def initialize(a)
    @a = a
  end
  def each
    @a.each { |x| yield x }
  end
end

b = Bag.new([3, 1, 2])
p b.to_a
p b.map { |x| x * 10 }
p b.select { |x| x > 1 }
p b.sort
p b.include?(2)
p b.min
p b.max
p b.sum
p b.inject(0) { |s, x| s + x }
p b.sort_by { |x| -x }
b.each { |x| puts x }
