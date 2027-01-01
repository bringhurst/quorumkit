package org.quorumkit.coordination;

import com.fasterxml.jackson.annotation.JsonProperty;
import com.fasterxml.jackson.annotation.JsonPropertyOrder;
import org.jspecify.annotations.NullMarked;

/// Two revisions identify a value. Recreating a path changes its birth revision, so a delayed
/// comparison cannot overwrite the new node even if both nodes contain the same bytes.
///
/// @param path absolute path of the node
/// @param creationRevision revision at which the node first appeared
/// @param lastModifiedRevision revision of its latest write, initially the creation revision
@NullMarked
@JsonPropertyOrder({"path", "created", "changed"})
public record Version(
    String path,
    @JsonProperty("created") long creationRevision,
    @JsonProperty("changed") long lastModifiedRevision) {}
