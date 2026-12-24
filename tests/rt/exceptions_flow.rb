class Calc
  def self.run(x)
    raise ArgumentError, "neg" if x < 0
    x * 2
  end
  def safe(x)
    Calc.run(x)
  rescue ArgumentError => e
    e.message
  ensure
    puts "safe done"
  end
end
puts Calc.new.safe(2)
puts Calc.new.safe(-1)
def pick
  begin
    v = 10
  rescue
    v = 20
  end
  v + 1
end
puts pick
begin
  [1, 2, 3].map { |i| raise "at #{i}" if i == 2; i }
  puts "no"
rescue => e
  puts e.message
end
def each_two
  yield 1
  yield 2
end
begin
  each_two { |v| raise "v#{v}" if v == 2; puts v }
rescue => e
  puts e.message
end
n = 0
while n < 3
  n += 1
  begin
    next if n == 1
    break if n == 3
    puts "n=#{n}"
  rescue
    puts "x"
  end
end
puts 10 % 3
begin
  10 % 0
rescue ZeroDivisionError
  puts "mod0"
end
