// Can etcd recover Steve and Shirley from the log alone?
// Save the database when it still says Dave. Only the Raft log we give
// back to etcd can account for versions two and three.
package etcd_test

import (
	"bytes"
	"context"
	"encoding/json"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
	"time"

	"github.com/stretchr/testify/require"
	"go.etcd.io/etcd/api/v3/etcdserverpb"
	client "go.etcd.io/etcd/client/v3"
	"go.etcd.io/etcd/server/v3/embed"
	"go.etcd.io/etcd/server/v3/storage/wal"
	"go.etcd.io/etcd/server/v3/storage/wal/walpb"
	"go.etcd.io/etcd/server/v3/verify"
	"go.etcd.io/raft/v3/raftpb"
	"go.uber.org/zap"
	"google.golang.org/protobuf/proto"
)

const key = "/registry/1042/name"

func runMember(t *testing.T, dir string, run func(context.Context, *client.Client)) {
	t.Helper()

	loopback := []url.URL{{Scheme: "http", Host: "127.0.0.1:0"}}
	cfg := embed.NewConfig()
	cfg.Dir = dir
	cfg.LogLevel = "fatal"
	cfg.ListenPeerUrls, cfg.AdvertisePeerUrls = loopback, loopback
	cfg.ListenClientUrls, cfg.AdvertiseClientUrls = loopback, loopback
	cfg.InitialCluster = cfg.InitialClusterFromName(cfg.Name)

	server, err := embed.StartEtcd(cfg)
	require.NoError(t, err)
	defer server.Close()

	ctx, cancel := context.WithTimeout(t.Context(), 20*time.Second)
	defer cancel()

	select {
	case <-server.Server.ReadyNotify():
	case err := <-server.Err():
		t.Fatalf("etcd startup: %v", err)
	case <-ctx.Done():
		t.Fatal(ctx.Err())
	}

	endpoint := server.Clients[0].Addr().String()
	c, err := client.New(client.Config{Endpoints: []string{endpoint}, DialTimeout: 5 * time.Second})
	require.NoError(t, err)
	defer c.Close()

	run(ctx, c)
}

// Keep the complete protobuf with each position. Lean can move an entry
// without knowing how etcd encodes a Put or a membership change.
type entry struct {
	Index  uint64 `json:"index"`
	Term   uint64 `json:"term,string"`
	Record []byte `json:"record"`
}

type image struct {
	Term      uint64  `json:"term,string"`
	Vote      uint64  `json:"vote,string"`
	Committed uint64  `json:"committed"`
	Entries   []entry `json:"entries"`
}

func readLog(t *testing.T, dir string) ([]byte, image) {
	t.Helper()

	log, err := wal.OpenForRead(nil, filepath.Join(dir, "member/wal"), &walpb.Snapshot{})
	require.NoError(t, err)

	// ReadAll closes the read-only descriptors.
	metadata, hard, entries, err := log.ReadAll()
	require.NoError(t, err)

	var member etcdserverpb.Metadata
	require.NoError(t, proto.Unmarshal(metadata, &member))
	require.NotZero(t, member.GetNodeID())
	require.Equal(t, member.GetNodeID(), hard.GetVote())
	require.Equal(t, uint64(len(entries)), hard.GetCommit())

	disk := image{Term: hard.GetTerm(), Vote: hard.GetVote(), Committed: hard.GetCommit()}
	for i, e := range entries {
		require.Equal(t, uint64(i+1), e.GetIndex())
		data, err := proto.Marshal(e)
		require.NoError(t, err)

		disk.Entries = append(disk.Entries, entry{e.GetIndex(), e.GetTerm(), data})
	}

	return metadata, disk
}

func replay(t *testing.T, before, after image) image {
	t.Helper()

	cut := len(before.Entries)
	require.Greater(t, len(after.Entries), cut)
	require.Equal(t, before.Entries, after.Entries[:cut])

	input, err := json.Marshal(map[string]any{"before": before, "suffix": after.Entries[cut:]})
	require.NoError(t, err)

	ctx, cancel := context.WithTimeout(t.Context(), 30*time.Second)
	defer cancel()

	cmd := exec.CommandContext(ctx, "lean", "-DwarningAsError=true", "--run", "Replay.lean")
	cmd.Stdin = bytes.NewReader(input)
	output, err := cmd.CombinedOutput()
	require.NoError(t, err, "%s", output)

	var result image
	require.NoError(t, json.Unmarshal(output, &result))
	require.Equal(t, after, result)

	return result
}

func restore(t *testing.T, db, metadata []byte, disk image) string {
	t.Helper()

	dir := t.TempDir()
	snap := filepath.Join(dir, "member/snap")
	require.NoError(t, os.MkdirAll(snap, 0700))
	require.NoError(t, os.WriteFile(filepath.Join(snap, "db"), db, 0600))

	var entries []*raftpb.Entry
	for _, e := range disk.Entries {
		var record raftpb.Entry
		require.NoError(t, proto.Unmarshal(e.Record, &record))
		entries = append(entries, &record)
	}

	log, err := wal.Create(nil, filepath.Join(dir, "member/wal"), metadata)
	require.NoError(t, err)

	hard := &raftpb.HardState{Term: &disk.Term, Vote: &disk.Vote, Commit: &disk.Committed}
	err = log.Save(hard, entries)
	require.NoError(t, log.Close())
	require.NoError(t, err)

	// Catch a database ahead of the log before waiting for a leader.
	require.NoError(t, verify.Verify(verify.Config{DataDir: dir, Logger: zap.NewNop()}))
	return dir
}

type version struct {
	name     string
	revision int64
}

func writeNames(t *testing.T, dir string, names ...string) []version {
	t.Helper()

	var versions []version
	runMember(t, dir, func(ctx context.Context, c *client.Client) {
		for _, name := range names {
			response, err := c.Put(ctx, key, name)
			require.NoError(t, err)

			versions = append(versions, version{name, response.Header.GetRevision()})
		}
	})

	return versions
}

func checkNames(t *testing.T, dir string, want []version) {
	t.Helper()

	runMember(t, dir, func(ctx context.Context, c *client.Client) {
		for i, v := range want {
			// Read the last name at the current revision to catch extra writes.
			revision := v.revision
			if i == len(want)-1 {
				revision = 0
			}

			r, err := c.Get(ctx, key, client.WithRev(revision))
			require.NoError(t, err)
			require.Len(t, r.Kvs, 1)

			got := r.Kvs[0]
			require.Equal(t, v.revision, got.GetModRevision())
			require.Equal(t, int64(i+1), got.GetVersion())
			require.Equal(t, v.name, string(got.GetValue()))
		}
	})
}

func TestRaftLog(t *testing.T) {
	dir := t.TempDir()
	original := writeNames(t, dir, "Dave")

	db, err := os.ReadFile(filepath.Join(dir, "member/snap/db"))
	require.NoError(t, err)
	metadata, before := readLog(t, dir)

	// Check the bytes past the zero when the client reads the second revision.
	updates := writeNames(t, dir, "Steve\x00鵝", "Shirley")
	current, after := readLog(t, dir)
	require.Equal(t, metadata, current)

	// Give both runs the same old database. Only the log changes.
	result := replay(t, before, after)
	checkNames(t, restore(t, db, metadata, before), original)
	checkNames(t, restore(t, db, metadata, result), append(original, updates...))

	t.Logf("Matched %d Raft entries and three versions of %s", len(result.Entries), key)
}
