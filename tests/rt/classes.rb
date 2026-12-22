class Point
  attr_reader :x, :y

  def initialize(x, y)
    @x = x
    @y = y
  end

  def +(other)
    Point.new(@x + other.x, @y + other.y)
  end

  def ==(other)
    other.is_a?(Point) && @x == other.x && @y == other.y
  end

  def to_s
    "(#{@x}, #{@y})"
  end

  def dist2
    @x * @x + @y * @y
  end
end

a = Point.new(1, 2)
b = Point.new(3, 4)
puts a
puts a + b
puts (a + b).dist2
puts a == Point.new(1, 2)
puts a == b
puts a.x
puts "point: #{b}"
p a.is_a?(Point)
puts a.class
puts a.class == Point

class Animal
  attr_accessor :name
  def initialize(name)
    @name = name
  end
  def speak
    "..."
  end
  def describe
    "#{name} says #{speak}"
  end
end

class Dog < Animal
  def speak
    "Woof"
  end
end

class Cat < Animal
  def initialize(name, lives = 9)
    super(name)
    @lives = lives
  end
  def speak
    "Meow"
  end
  def lives
    @lives
  end
end

d = Dog.new("Rex")
c = Cat.new("Tom")
puts d.describe
puts c.describe
puts c.lives
puts Cat.new("Zed", 3).lives
d.name = "Max"
puts d.name
puts d.is_a?(Animal)
puts d.is_a?(Cat)
pets = [d, c]
pets.each { |pet| puts pet.speak }
puts pets.map { |pet| pet.name }.join(",")

class Counter
  def initialize
    @n = 0
  end
  def inc
    @n += 1
    self
  end
  def value
    @n
  end
  def self.start
    new
  end
end
cnt = Counter.start
cnt.inc.inc.inc
puts cnt.value
