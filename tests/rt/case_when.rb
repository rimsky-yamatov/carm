def grade(n)
  case n
  when 90..100 then "A"
  when 80...90 then "B"
  when 70...80 then "C"
  else "F"
  end
end
puts grade(95)
puts grade(85)
puts grade(72)
puts grade(10)

def kind(x)
  case x
  when Integer then "int"
  when String, Symbol then "text"
  when Array then "array"
  when Hash then "hash"
  when nil then "nil"
  when true then "true"
  else "other"
  end
end
puts kind(1)
puts kind("s")
puts kind(:s)
puts kind([1])
puts kind({a: 1})
puts kind(nil)
puts kind(true)

x = 3
case x
when 1, 2
  puts "low"
when 3, 4
  puts "mid"
end

day = :sat
case day
when :sat, :sun then puts "weekend"
else puts "weekday"
end

n = 15
r = case
    when n % 15 == 0 then "FizzBuzz"
    when n % 5 == 0 then "Buzz"
    when n % 3 == 0 then "Fizz"
    else n
    end
puts r

v = case 7 when 1 then "one" when 7 then "seven" end
puts v
w = case 8 when 1 then "one" end
p w
y = case "abc"
    when "abc" then 1
    when "def" then 2
    end
puts y
items = [1, "two", :three, nil]
items.each do |it|
  d = case it
      when Integer then "i"
      when String then "s"
      when Symbol then "y"
      when nil then "n"
      else "?"
      end
  puts d
end
total = 0
[5, 50, 500].each do |t|
  case t
  when 0..9 then total += 1
  when 10..99 then total += 10
  else total += 100
  end
end
puts total
z = 0
case 5
when 5
  z = 1
else
  z = 2
end
puts z
