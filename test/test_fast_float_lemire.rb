# frozen_string_literal: true

require 'minitest/autorun'
require 'fast_float_lemire'

class TestFastFloatLemire < Minitest::Test
  def test_version
    refute_nil FastFloatLemire::VERSION
  end

  def test_parse_simple_integer
    assert_equal 123.0, FastFloatLemire.parse('123')
  end

  def test_parse_simple_decimal
    assert_equal 1.5, FastFloatLemire.parse('1.5')
  end

  def test_parse_simple_decimal_bit_exact
    %w[
      7.56 4.69 1.14 1.118 8.806 10.274
      -7.56 -1.118 -10.274 +7.56
      0.0 -0.0 -0.000 0.001 007.56
    ].each do |string|
      assert_bit_exact(string)
    end
  end

  def test_parse_simple_decimal_digit_limits
    %w[999.999 -999.999 100.001 9999.999 999.9999 -1000.001 1.1185].each do |string|
      assert_bit_exact(string)
    end
  end

  def test_parse_simple_decimal_random
    random = Random.new(7_560)

    5_000.times do
      integer = Array.new(random.rand(1..3)) { random.rand(10) }.join
      fraction = Array.new(random.rand(1..3)) { random.rand(10) }.join

      assert_bit_exact("#{integer}.#{fraction}")
    end
  end

  def test_parse_negative
    assert_equal(-3.14, FastFloatLemire.parse('-3.14'))
  end

  def test_parse_scientific_notation
    assert_equal 1e10, FastFloatLemire.parse('1e10')
  end

  def test_parse_negative_exponent
    assert_equal 1e-10, FastFloatLemire.parse('1e-10')
  end

  def test_parse_decimal_exponent_minus107
    [
      '7.57E-105',
      '88.88487E-102',
      '-3.8257689089928e-94',
      '131e-107',
      '978e-107',
      '163579413e-107',
      '518015565829058e-107'
    ].each do |string|
      assert_bit_exact(string)
    end
  end

  def test_parse_subnormal
    %w[
      5e-324 3e-324 2.4703282292062328e-324 -3e-324
      7.4e-324 7.5e-324 2E-316 -2E-316 1.2345678901234567e-310
    ].each do |string|
      assert_bit_exact(string)
    end
  end

  def test_parse_underflow_to_zero
    %w[2.4703282292062327e-324 1e-324 1e-342].each do |string|
      assert_equal '0.0', FastFloatLemire.parse(string).to_s
      assert_equal '-0.0', FastFloatLemire.parse("-#{string}").to_s
    end
  end

  def test_parse_smallest_normal_boundary
    %w[
      2.2250738585072011e-308 2.2250738585072012e-308 2.2250738585072014e-308
      -2.2250738585072011e-308 -2.2250738585072012e-308
    ].each do |string|
      assert_bit_exact(string)
    end
  end

  def test_parse_subnormal_random
    random = Random.new(3_240)

    5_000.times do
      assert_bit_exact("#{random.rand((10**18)...(10**19))}e-#{random.rand(327..341)}")
    end
  end

  def test_parse_exact_tie
    %w[
      6619989268846607.5 -6619989268846607.5 6_619_989_268_846_607.5
      27097930181499686.0 9007199254740993 9007199254740993.0 1e23
    ].each do |string|
      assert_bit_exact(string)
    end
  end

  # A tie is an odd 54-bit integer divided by a power of two. With up to 19
  # digits and a negative decimal exponent, that needs an exponent from -4 to -1.
  def test_parse_exact_tie_and_neighbours_for_each_negative_exponent
    (1..4).each do |exponent|
      [(2**53) + 1, (2**53) + 3, (2**53) + 12_345, (2**53) + 12_347].each do |odd|
        tie = odd * (5**exponent)

        [tie - 1, tie, tie + 1].each do |mantissa|
          assert_bit_exact("#{mantissa}e-#{exponent}")
          assert_bit_exact("-#{mantissa}e-#{exponent}")
        end
      end
    end
  end

  # Above a tie by a tiny fraction of the last mantissa bit, so these round up.
  def test_parse_barely_above_tie
    %w[
      20122117600209077e-37 98173791880674469e-5 61582885509304474e-13 3100155778123008e-38
      1152921504606847105
    ].each do |string|
      assert_bit_exact(string)
    end
  end

  def test_parse_exact_tie_rounding_up_to_power_of_two
    assert_bit_exact('9007199254740991.5')
    assert_bit_exact('-9007199254740991.5')
  end

  def test_parse_overflow_boundary
    assert_equal Float::MAX, FastFloatLemire.parse('1.7976931348623158e308')
    assert_equal(-Float::MAX, FastFloatLemire.parse('-1.7976931348623158e308'))
    assert_equal Float::INFINITY, FastFloatLemire.parse('1.7976931348623159e308')
    assert_equal Float::INFINITY, FastFloatLemire.parse('1.8e308')
    assert_equal(-Float::INFINITY, FastFloatLemire.parse('-1.7976931348623159e308'))
  end

  def test_parse_pi
    assert_bit_exact('3.141592653589793')
  end

  def test_parse_e
    assert_bit_exact('2.718281828459045')
  end

  def test_parse_zero
    assert_equal 0.0, FastFloatLemire.parse('0')
    assert_equal 0.0, FastFloatLemire.parse('0.0')
  end

  def test_parse_infinity
    assert_equal Float::INFINITY, FastFloatLemire.parse('inf')
    assert_equal Float::INFINITY, FastFloatLemire.parse('Infinity')
    assert_equal(-Float::INFINITY, FastFloatLemire.parse('-inf'))
  end

  def test_parse_nan
    assert FastFloatLemire.parse('nan').nan?
    assert FastFloatLemire.parse('NaN').nan?
  end

  def test_parse_with_leading_whitespace
    assert_equal 1.5, FastFloatLemire.parse('  1.5')
  end

  def test_parse_with_plus_sign
    assert_equal 1.5, FastFloatLemire.parse('+1.5')
  end

  # Float() and String#to_f accept this form only since Ruby 3.4.
  def test_parse_exponent_after_decimal_point
    assert_equal 100.0, FastFloatLemire.parse('1.e2')
    assert_equal 100_000.0, FastFloatLemire.parse('1_000.e2')
  end

  def test_parse_underscores_between_digits
    %w[
      1_000 -1_000.5 1_000.2_5 .5_5 1e1_0 1e-1_0 1_0E+1_0
      1_000.123456789012345678901 -1_000_000_000_000_000_000_000.5
      12345678901234567890_1 12345678901234567890e1_0 1_2e-3_20
      9_007_199_254_740_993.00000000001
      12_345678901234567890e-1_0 12_345678901234567890E+1_0
    ].each do |string|
      assert_bit_exact(string)
    end

    assert_equal Float::INFINITY, FastFloatLemire.parse('1_0e400')
  end

  def test_parse_stops_at_invalid_underscore
    %w[
      1__000 1_.5 1._5 1_e5 1e_5 1e+_5 1e1__0 1.5__0 1_000__0.5 1_ 1_000_ 1_000_x 0_x10
      _1 -_1 ._5 1_000._5 1_000_.5
      12345678901234567890_ 12345678901234567890_x 12345678901234567890__5
      12345678901234567890_.5 12345678901234567890._5
      12345678901234567890_e5 12345678901234567890e_5 12345678901234567890e1__0
      1_2345678901234567890__5
    ].each do |string|
      assert_equal string.to_f, FastFloatLemire.parse(string), string
    end
  end

  def test_parse_hexadecimal
    {
      '0x1A' => 26.0, '-0x10' => -16.0, '0x1.8p1' => 3.0, '0x1_0' => 16.0, '-0x1_0' => -16.0,
      '0xf_f' => 255.0, '0x1.8_0p1' => 3.0, '0x1p1_0' => 1024.0, '0X1_F.8P+1' => 63.0,
      '0x1_0p-1' => 8.0, '0xab_cdef' => 11_259_375.0, '0xAB_CDEF' => 11_259_375.0
    }.each do |string, expected|
      assert_equal expected, FastFloatLemire.parse(string), string
    end
  end

  def test_parse_hexadecimal_stops_at_invalid_underscore
    ['0x1__0', '0x1_', '0x1_.8', '0x1._8', '0x1_p1', '0x1p_1', '0x1_g', '0x1_x',
     '0x1 0_1'].each do |string|
      assert_equal 1.0, FastFloatLemire.parse(string), string
    end
    assert_equal 0.0, FastFloatLemire.parse('0x_10')
  end

  def test_parse_twenty_digits
    assert_bit_exact('99999999999999999999')
    assert_bit_exact('9.9999999999999999999')
  end

  def test_parse_longer_than_1000_bytes
    assert_equal 1234.0, FastFloatLemire.parse("#{' ' * 999}1234")
    assert_equal 15.0, FastFloatLemire.parse("#{'0' * 999}15")
    assert_equal 1.5, FastFloatLemire.parse("#{'0' * 1000}1.5")
    assert_equal 1.5e-10, FastFloatLemire.parse("0.#{'0' * 1000}15e991")
    assert_equal 1.0, FastFloatLemire.parse("1.#{'0' * 2000}")
    assert_equal 1.25, FastFloatLemire.parse("125#{'0' * 2000}e-2002")
  end

  def test_parse_longer_than_1000_bytes_with_underscores
    assert_equal 1000.5, FastFloatLemire.parse("#{' ' * 5000}1_000.5")
    assert_equal 12_345_678_901_234_567_890.0,
                 FastFloatLemire.parse("#{'0' * 5000}1_2345678901234567890")
    assert_equal 1.25, FastFloatLemire.parse("1_25#{'0' * 5000}e-5_002")
  end

  # Float() caps the exponent and returns a wrong value for the first two.
  def test_parse_exponent_cancelled_out_by_digits
    assert_equal 1.0, FastFloatLemire.parse("0.#{'0' * 100_000}1e100001")
    assert_equal 1.0, FastFloatLemire.parse("1#{'0' * 100_000}e-100000")
    assert_equal Float::INFINITY, FastFloatLemire.parse("0.#{'0' * 10_000}1e100001")
  end

  def test_parse_huge_exponent
    # The first two become a small exponent when they wrap around 32 or 64 bits
    [(2**32) + 1, (2**64) + 1, '9' * 50].each do |exponent|
      assert_equal Float::INFINITY, FastFloatLemire.parse("1e#{exponent}")
    end
    assert_equal 0.0, FastFloatLemire.parse("1e-#{'9' * 50}")
    assert_equal 0.0, FastFloatLemire.parse("0e#{'9' * 50}")
  end

  def test_parse_ignores_trailing_text
    ['1.5x', '1.5 2', '1_000 USD', '1,5', '1.2.3', '1e', '1e+', '1_000e', '1_000ex',
     '1_2345678901234567890ex', "12345678901234567890#{'x' * 2000}_",
     "1_2345678901234567890 #{'x_1' * 2000}", '12345678901234567890 1_0',
     "abc_#{'1_0' * 2000}"].each do |string|
      assert_equal string.to_f, FastFloatLemire.parse(string), string
    end
  end

  def test_parse_without_number
    ['', ' ', '-', '.', 'e5', 'abc', '_'].each do |string|
      assert_equal 0.0, FastFloatLemire.parse(string), string
    end
  end

  def test_parse_special_values_ignore_trailing_text
    assert_equal Float::INFINITY, FastFloatLemire.parse('info')
    assert_equal(-Float::INFINITY, FastFloatLemire.parse('-INFx'))
    assert FastFloatLemire.parse('nanx').nan?
    assert FastFloatLemire.parse('-nan').nan?
  end

  def test_parse_array_underscores_and_long_input
    input = ['1_000.123456789012345678901', '1__000', "#{' ' * 999}1234", '0x1_0']

    assert_equal [1000.1234567890124, 1.0, 1234.0, 16.0], FastFloatLemire.parse_array(input)
  end

  def test_parse_array
    result = FastFloatLemire.parse_array(['1.0', '2.0', '3.0'])
    assert_equal [1.0, 2.0, 3.0], result
  end

  def test_parse_array_empty
    assert_equal [], FastFloatLemire.parse_array([])
  end

  def test_parse_array_complex
    input = ['3.141592653589793', '2.718281828459045', '1.4142135623730951']
    result = FastFloatLemire.parse_array(input)

    input.each_with_index do |str, i|
      assert_bit_exact(str, result[i])
    end
  end

  def test_parse_array_subnormal_and_exact_tie
    input = %w[3e-324 2.2250738585072012e-308 6619989268846607.5]
    result = FastFloatLemire.parse_array(input)

    input.each_with_index do |str, i|
      assert_bit_exact(str, result[i])
    end
  end

  def test_roundtrip
    values = [0.1, 0.2, 0.3, 1.0 / 3, Math::PI, Math::E, 1e10, 1e14, 1e-10]
    values.each do |v|
      parsed = FastFloatLemire.parse(v.to_s)
      assert_equal v, parsed, "Roundtrip failed for #{v}"
    end
  end

  def test_type_error_on_non_string
    assert_raises(TypeError) { FastFloatLemire.parse(123) }
    assert_raises(TypeError) { FastFloatLemire.parse(nil) }
  end

  def test_argument_error_on_null_byte
    assert_raises(ArgumentError) { FastFloatLemire.parse("1\0") }
    assert_raises(ArgumentError) { FastFloatLemire.parse_array(["1_0\0"]) }
  end

  def test_type_error_on_non_string_array_element
    assert_raises(TypeError) { FastFloatLemire.parse_array(['1_0', nil]) }
  end

  def test_type_error_on_non_array
    assert_raises(TypeError) { FastFloatLemire.parse_array('not an array') }
  end

  private

  # == and eql? treat 0.0 and -0.0 as equal; pack('G') compares the bits.
  def assert_bit_exact(string, actual = FastFloatLemire.parse(string))
    assert_equal [Float(string)].pack('G'), [actual].pack('G'),
                 "#{string} did not parse bit-exactly"
  end
end
