class MyError < StandardError
end
puts "start"
raise MyError, "last"
