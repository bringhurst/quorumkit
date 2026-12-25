package org.quorumkit.shop;

import java.util.Base64;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.bpcon.Drawing;
import org.quorumkit.bpcon.VoterKey;

/// The published shop roster and one customer's receipt from tests/c/bpcon/fixture.h.
@NullMarked
public final class MoonVotes {
  private MoonVotes() {}

  /// {@return the drawing Ada entered, with each voter's test key}
  public static Drawing drawing() {
    var voters =
        List.of(
            new VoterKey("8a88e3dd7409f195fd52db2d3cba5d72ca6709bf1d94121bf3748801b40f6f5c"),
            new VoterKey("8139770ea87d175f56a35466c34c7ecccb8d8a91b4ee37a25df60f5b8fc9b394"),
            new VoterKey("ed4928c628d1c2c6eae90338905995612959273a5c63f93636c14614ac8737d1"),
            new VoterKey("ca93ac1705187071d67b83c7ff0efe8108e8ec4530575d7726879333dbdabe7c"));
    return new Drawing("moon", 7, voters, 3);
  }

  /// {@return an untrusted copy of the votes from A, B and D}
  public static byte[] receipt() {
    return Base64.getMimeDecoder()
        .decode(
            """
            A1F1b3J1bUtpdC9CUENvbi8xL3ZvdGVyLwIEbW9vbgAAAAAAAAAHBIqI4910CfGV/VLbLTy6XXLK
            Zwm/HZQSG/N0iAG0D29cgTl3Dqh9F19Wo1Rmw0x+zMuNipG07jeiXfYPW4/Js5TtSSjGKNHCxurp
            AziQWZVhKVknOlxj+TY2wUYUrIc30cqTrBcFGHBx1nuDx/8O/oEI6OxFMFdddyaHkzPb2r58AAAA
            AAAAAAMAAAAAAAABAlN0ZXZlAADM6GrU8QcIucx/s4542OYUoMerN/VQne9kUr6Zf8smeJi74obi
            SpKJ0p88Ej+KcVDy5kF8SjaUfliBUVZeWA4HAWouTJJr8u+ZGggpd5aMD13+tUnEmZhaOwkoRVYl
            TUh3cu7Shwp9Pwrq6Mt0hcwObv7CzPBXbmYy4j2AwBK4BwUD0HhIImkGoqsBQ7U0uFxB5rhtcQ8G
            5BAeTFo6G1/CbqhHJxI9NjhA/cNPJl9ZF8PVXktb8cox6gGgMEaafMLeCw==
            """);
  }
}
