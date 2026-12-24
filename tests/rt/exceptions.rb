class MyError < StandardError
end
class Detail < MyError
  def initialize(code)
    super("code #{code}")
    @code = code
  end
  attr_reader :code
end

begin
  raise "boom"
rescue => e
  puts e.message
  puts e.class
end

begin
  raise Detail.new(7)
rescue MyError => e
  puts e.message, e.code
end

def div(a, b)
  a / b
rescue ZeroDivisionError => e
  puts "rescued: #{e.message}"
  -1
end
puts div(7, 2)
puts div(1, 0)

def deep(n)
  raise ArgumentError, "bottom" if n == 0
  deep(n - 1)
  puts "not reached"
end

begin
  deep(3)
rescue TypeError
  puts "wrong"
rescue MyError, ArgumentError => e
  puts "got #{e.message}"
ensure
  puts "ensure 1"
end

begin
  begin
    raise MyError
  ensure
    puts "inner ensure"
  end
rescue => e
  puts e.message
end

tries = 0
begin
  tries += 1
  raise "again" if tries < 3
  puts "done after #{tries}"
rescue RuntimeError
  retry
end

x = begin
  Integer
  "ok"
rescue
  "ng"
else
  "else"
end
puts x
y = (raise "m") rescue "modifier"
puts y

begin
  begin
    raise "first"
  rescue => e
    raise
  end
rescue => e2
  puts "re-raised #{e2.message}"
end

[1, 2, 3].each do |i|
  begin
    raise "odd #{i}" if i.odd?
    puts "even #{i}"
  rescue => err
    puts err.message
  end
end
