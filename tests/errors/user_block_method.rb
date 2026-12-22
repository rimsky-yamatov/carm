class A
  def each
    yield 1
  end
end
A.new.each { |x| puts x }
