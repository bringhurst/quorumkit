package org.quorumkit.registry;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.util.ArrayList;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;

/// Alice and Bob each file request 7 for a certified copy. Both fees come out of the same $100
/// fund. Alice loses her receipt. Should her next copy show $99 or $98? Keep all 100 receipts for
/// the life of the fund. See Ongaro's dissertation, section 6.3.
@NullMarked
public final class Till {
  private static final int CREDIT = 100;
  private static final int FORMAT = 1;

  private final List<Receipt> book;

  private Till(List<Receipt> book) {
    this.book = List.copyOf(book);
  }

  /// The number belongs to one applicant. Keep the spelling and number across attempts.
  @NullMarked
  public record Request(String applicant, long number, String name) {
    public Request {
      if (number <= 0) {
        throw new IllegalArgumentException("Start request numbers at one");
      }
      checkName(applicant);
      checkName(name);
    }

    private static void checkName(String text) {
      if (text.isBlank()
          || text.length() > 255
          || !UTF_8.newEncoder().canEncode(text)
          || text.getBytes(UTF_8).length > 255) {
        throw new IllegalArgumentException("Choose a name of 1 to 255 UTF-8 bytes");
      }
    }

    private boolean sameNumber(Request other) {
      return number == other.number && applicant.equals(other.applicant);
    }
  }

  /// The till answers after it applies the request, including on a retry.
  @NullMarked
  public sealed interface Result permits Receipt, Refusal {}

  /// The balance just after this charge. A duplicate gets a copy of this receipt.
  @NullMarked
  public record Receipt(Request request, int balance) implements Result {}

  /// The request reused a number with a new spelling or the fund ran out.
  @NullMarked
  public enum Refusal implements Result {
    NUMBER_IN_USE,
    OUT_OF_CREDIT
  }

  public int balance() {
    return CREDIT - book.size();
  }

  public static StateMachine<Till, Request, Result> machine() {
    return StateMachine.returningCustomResult(
            new Till(List.of()), Codec.of(Till::encode, Till::decode), Till::charge)
        .snapshotsWith("till/1", Codec.of(Till::snapshot, Till::restore));
  }

  private Transition<Till, Result> charge(Request request) {
    // Even after the last dollar goes, Alice can ask for the receipt we already issued.
    for (var receipt : book) {
      if (receipt.request().sameNumber(request)) {
        Result result = receipt.request().equals(request) ? receipt : Refusal.NUMBER_IN_USE;
        return new Transition<>(this, result);
      }
    }

    if (balance() == 0) {
      return new Transition<>(this, Refusal.OUT_OF_CREDIT);
    }

    var receipt = new Receipt(request, balance() - 1);
    // Each replica starts from the same state. Leave the previous book untouched.
    var receipts = new ArrayList<>(book);
    receipts.add(receipt);
    return new Transition<>(new Till(receipts), receipt);
  }

  // One byte each for the format and both lengths. The longest request takes 521 bytes.
  private static byte[] encode(Request request) {
    var applicant = request.applicant().getBytes(UTF_8);
    var name = request.name().getBytes(UTF_8);
    var out = ByteBuffer.allocate(3 + applicant.length + Long.BYTES + name.length);
    out.put((byte) FORMAT).put((byte) applicant.length).put(applicant).putLong(request.number());
    return out.put((byte) name.length).put(name).array();
  }

  private static Request decode(byte[] bytes) {
    var input = ByteBuffer.wrap(bytes);
    var request = readRequest(input);
    checkEnd(input);
    return request;
  }

  private static Request readRequest(ByteBuffer input) {
    checkFormat(input);
    return new Request(readName(input), input.getLong(), readName(input));
  }

  private static String readName(ByteBuffer input) {
    var bytes = new byte[Byte.toUnsignedInt(input.get())];
    input.get(bytes);
    try {
      return UTF_8.newDecoder().decode(ByteBuffer.wrap(bytes)).toString();
    } catch (CharacterCodingException invalid) {
      throw new IllegalArgumentException("Invalid UTF-8 name", invalid);
    }
  }

  // Save each original result with the request. A new owner can answer a retry without charging
  // the fund again or asking the printer what came out before the power cut.
  private byte[] snapshot() {
    var requests = book.stream().map(receipt -> encode(receipt.request())).toList();
    int size = requests.stream().mapToInt(bytes -> bytes.length + Integer.BYTES).sum();
    var out = ByteBuffer.allocate(2 + size);
    out.put((byte) FORMAT).put((byte) book.size());
    for (int i = 0; i < book.size(); i++) {
      out.put(requests.get(i)).putInt(book.get(i).balance());
    }
    return out.array();
  }

  private static Till restore(byte[] bytes) {
    var input = ByteBuffer.wrap(bytes);
    checkFormat(input);
    int count = Byte.toUnsignedInt(input.get());
    var receipts = new ArrayList<Receipt>();
    for (int i = 0; i < count; i++) {
      var request = readRequest(input);
      int balance = input.getInt();
      // A valid book spends one dollar per entry and never charges a ticket twice.
      if (balance < 0
          || balance != CREDIT - i - 1
          || receipts.stream().anyMatch(receipt -> request.sameNumber(receipt.request()))) {
        throw new IllegalArgumentException("Invalid receipt book");
      }
      receipts.add(new Receipt(request, balance));
    }
    checkEnd(input);
    return new Till(receipts);
  }

  private static void checkFormat(ByteBuffer input) {
    if (input.get() != FORMAT) {
      throw new IllegalArgumentException("Unknown till format");
    }
  }

  private static void checkEnd(ByteBuffer input) {
    if (input.hasRemaining()) {
      throw new IllegalArgumentException("Extra bytes after the record");
    }
  }
}
