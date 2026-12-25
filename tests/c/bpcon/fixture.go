// Can a customer check A, B and D's votes with a different library?
// Run `go run fixture.go` here with Go 1.27 or later. Anyone can sign
// with these seeds. Use them only to reproduce the test drawing.
package main

import (
	"bytes"
	"crypto/ed25519"
	"crypto/mldsa"
	"crypto/sha3"
	"encoding/binary"
	"os"
)

func check(err error) {
	if err != nil {
		panic(err)
	}
}

func main() {
	var ed [4]ed25519.PrivateKey
	var ml [4]*mldsa.PrivateKey
	var roster []byte

	body := []byte("QuorumKit/BPCon/2/voter/\x02\x04moon")
	body = binary.BigEndian.AppendUint64(body, 7) // Configuration.
	body = append(body, 4)

	for i := range ed {
		ed[i] = ed25519.NewKeyFromSeed(bytes.Repeat([]byte{byte(i + 1)}, 32))
		key, err := mldsa.NewPrivateKey(mldsa.MLDSA65(), bytes.Repeat([]byte{byte(i + 129)}, 32))
		check(err)
		ml[i] = key

		pair := append(ed[i].Public().(ed25519.PublicKey), key.PublicKey().Bytes()...)
		roster = append(roster, pair...)
		label := sha3.Sum512(pair)
		body = append(body, label[:]...)
	}

	body = binary.BigEndian.AppendUint64(body, 3)   // Slot.
	body = binary.BigEndian.AppendUint64(body, 258) // Ballot.
	body = append(body, "Steve\x00"...)

	// FIPS 204, Algorithm 2. Use the deterministic option and an empty
	// context so two runs give the same test file.
	seats := []byte{0, 1, 3}
	receipt := append([]byte{byte(len(seats))}, body...)
	for _, seat := range seats {
		text := append(body, seat)
		signature, err := ml[seat].SignDeterministic(text, &mldsa.Options{})
		check(err)

		receipt = append(receipt, seat)
		receipt = append(receipt, ed25519.Sign(ed[seat], text)...)
		receipt = append(receipt, signature...)
	}

	check(os.WriteFile("moon.keys", roster, 0644))
	check(os.WriteFile("moon.votes", receipt, 0644))
}
