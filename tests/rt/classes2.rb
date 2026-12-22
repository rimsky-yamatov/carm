class Shape
  PI = 3
  attr_reader :name
  def initialize(name)
    @name = name
  end
  def area
    0
  end
  def to_s
    "#{name}: #{area}"
  end
  def <=>(other)
    area <=> other.area
  end
end

class Circle < Shape
  def initialize(r)
    super("circle")
    @r = r
  end
  def area
    PI * @r * @r
  end
end

class Rect < Shape
  def initialize(w, h)
    super("rect")
    @w = w
    @h = h
  end
  def area
    @w * @h
  end
end

shapes = [Circle.new(2), Rect.new(3, 5), Rect.new(1, 1)]
shapes.each { |s| puts s }
puts shapes.map { |s| s.area }.sum
sorted = shapes.sort
puts sorted.map { |s| s.name }.join(" ")
puts shapes.min.to_s
puts shapes.max_by { |s| s.area }.name
puts Shape::PI

class Stack
  def initialize
    @items = []
  end
  def push(x)
    @items << x
    self
  end
  def pop
    @items.pop
  end
  def peek
    @items.last
  end
  def size
    @items.length
  end
  def empty?
    @items.empty?
  end
end
st = Stack.new
st.push(1).push(2).push(3)
puts st.size
puts st.pop
puts st.peek
puts st.empty?
st.pop
st.pop
puts st.empty?
puts st.pop.nil?

class Node
  attr_accessor :value, :next_node
  def initialize(value, next_node = nil)
    @value = value
    @next_node = next_node
  end
end
list = Node.new(1, Node.new(2, Node.new(3)))
cur = list
total = 0
while cur
  total += cur.value
  cur = cur.next_node
end
puts total

class Account
  attr_reader :balance
  def initialize(balance = 0)
    @balance = balance
  end
  def deposit(n)
    @balance += n
    self
  end
  def withdraw(n)
    if n > @balance
      puts "insufficient"
    else
      @balance -= n
    end
    self
  end
  private
  def secret
    42
  end
end
acc = Account.new
acc.deposit(100).withdraw(30).withdraw(500)
puts acc.balance
puts Account.new(5).balance

class Temp
  attr_writer :deg
  def initialize
    @deg = 0
  end
  def deg
    @deg
  end
end
t = Temp.new
t.deg = 21
puts t.deg
puts t.respond_to?(:deg)
puts t.respond_to?(:nothing)
puts t.send(:deg)
h = {}
h[:a] = Temp.new
h[:a].deg = 7
puts h[:a].deg
class Greeter
  def self.hello(name)
    "hello #{name}"
  end
  def self.twice(name)
    hello(name) + " " + hello(name)
  end
end
puts Greeter.hello("x")
puts Greeter.twice("y")
x = Object.new
puts x.class
puts nil.class
puts 5.class
puts "s".class
puts [].class
puts({}.class)
puts :s.class
puts Circle.superclass
puts Circle.name
