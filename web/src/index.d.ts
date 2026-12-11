export type OutputFormat = 'htj2k' | 'jph' | 'part1' | 0 | 1 | 2;

export interface FetchOptions {
  /** Discard level: each level halves the width and height. Default 0. */
  discard?: number;
  /** Output: an HTJ2K codestream (default), a JPH file, or the reduced Part 1 codestream. */
  format?: OutputFormat;
  /** HTJ2K: keep the quality layers instead of merging them into one. */
  keepLayers?: boolean;
  /** Always fetch the whole file. */
  wholeFile?: boolean;
  /** Size reads and switch strategy from measured timings (default true). */
  adaptive?: boolean;
  readAhead?: number;
  maxReadAhead?: number;
  firstRead?: number;
  wholeFileBelow?: number;
  minDiscardForWalk?: number;
  maxWalkRequests?: number;
  /**
   * When the file's layers have the sizes the Second Life viewer gives them, read the
   * layers below the last one in one request. The output is the same. Default true.
   */
  useLayerLadder?: boolean;
  /** Keep at most this many quality layers (0: all; fewer bytes, lower quality). */
  maxLayers?: number;
  /**
   * For a file with the Second Life layer sizes, drop the top ceil(discard / 2) layers
   * (fewer bytes, slightly lower quality than a full decode). Default false.
   */
  approximate?: boolean;
  /** Extra request headers, for URL sources. */
  headers?: Record<string, string>;
  withCredentials?: boolean;
}

export interface FetchResult {
  data: Uint8Array;
  width: number;
  height: number;
  sourceSize: number;
  bytesRead: number;
  requests: number;
  /** 'whole_file', 'walk', 'ladder', 'walk+rest' or 'ladder+rest' */
  strategy: string;
  switchReason: string;
  /** Progression order of the source: 'LRCP' or 'RLCP' */
  progression: string;
  /** Quality layers in the source */
  layers: number;
  /** Quality layers in the output (fewer when maxLayers or approximate dropped some) */
  layersKept: number;
  /** The source had the Second Life viewer's layer sizes */
  layerLadder: boolean;
  /** Decomposition levels in the source, and in the output */
  levelsBefore: number;
  levelsAfter: number;
  /** Why the strategy was chosen */
  reason: string;
  rttMs: number;
  bandwidth: number;
  readAhead: number;
}

/** Reads `length` bytes at `offset`, synchronously. */
export type Reader = (offset: number, length: number) => { bytes: Uint8Array; total?: number };

export const Format: { readonly htj2k: 0; readonly jph: 1; readonly part1: 2 };
export function loadModule(moduleOptions?: object): Promise<unknown>;
export function rangeReader(
  url: string,
  options?: { headers?: Record<string, string>; withCredentials?: boolean; stats?: object[] },
): Reader;
export function bufferReader(buffer: ArrayBuffer | Uint8Array): Reader;
/** In a Web worker (or Node.js with a reader). */
export function fetchImage(source: string | Reader, options?: FetchOptions): Promise<FetchResult>;
export function version(): Promise<string>;

/** On the page: a pool of module workers running worker.mjs. */
export class J2kFetcher {
  constructor(options?: { workers?: number; workerUrl?: URL | string });
  fetch(url: string | URL, options?: FetchOptions): Promise<FetchResult>;
  terminate(): void;
}
