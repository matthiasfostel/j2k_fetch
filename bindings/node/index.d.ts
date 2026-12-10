export type OutputFormat = 'htj2k' | 'jph' | 'part1' | 0 | 1 | 2;
/** Progression order of the HTJ2K output: the input's (default), LRCP, or RLCP (resolutions first). */
export type OutputProgression = 'input' | 'lrcp' | 'rlcp' | -1 | 0 | 1;

export interface FetchOptions {
  /** Discard level: each level halves the width and height. Default 0. */
  discard?: number;
  /** An HTJ2K codestream (default), a JPH file, or the reduced Part 1 codestream. */
  format?: OutputFormat;
  /** HTJ2K: keep the quality layers instead of merging them into one. */
  keepLayers?: boolean;
  /** HTJ2K: progression order of the output. Default 'input'. */
  progression?: OutputProgression;
  /** Transcoder threads; 0 = all hardware threads. Default 1. */
  threads?: number;
  wholeFile?: boolean;
  /**
   * When the reduction can't handle the file (tile-part COD/COC/POC/PPT, PPM, POC, an
   * order other than LRCP / RLCP, ...), fetch it whole and return it at full size
   * instead of rejecting: `reduced` is then false, and the caller applies the discard
   * level itself. Default false.
   */
  unreducedFallback?: boolean;
  adaptive?: boolean;
  readAhead?: number;
  maxReadAhead?: number;
  firstRead?: number;
  wholeFileBelow?: number;
  minDiscardForWalk?: number;
  maxWalkRequests?: number;
}

export interface FetchResult {
  data: Buffer;
  width: number;
  height: number;
  sourceSize: number;
  bytesRead: number;
  requests: number;
  /** 'whole_file', 'walk', 'walk+rest', or 'whole_file_unreduced' (unreducedFallback) */
  strategy: string;
  /**
   * False when unreducedFallback returned the whole file at full size: width, height
   * and levelsAfter are then the full image's, and `reason` says why it wasn't reduced.
   */
  reduced: boolean;
  switchReason: string;
  /** Progression order of the source: 'LRCP' or 'RLCP' */
  progression: string;
  /** Quality layers in the source */
  layers: number;
  /** Decomposition levels in the source, and in the output */
  levelsBefore: number;
  levelsAfter: number;
  /** Why the strategy was chosen */
  reason: string;
  rttMs: number;
  bandwidth: number;
  readAhead: number;
}

export const Format: { readonly htj2k: 0; readonly jph: 1; readonly part1: 2 };
export const Progression: { readonly input: -1; readonly lrcp: 0; readonly rlcp: 1 };
/** source: an http(s) URL, a file path or file: URL, or the bytes. */
export function fetchImage(source: string | URL | Uint8Array, options?: FetchOptions): Promise<FetchResult>;
export function info(): { version: string; http: boolean };
