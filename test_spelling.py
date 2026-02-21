import json
from collections import defaultdict

with open(r'C:\Users\davie\dev\sermon-scribe\bibles\kjv.json', 'r') as f:
    data = json.load(f)

verses = data['verses']
print(f'Loaded {len(verses)} verses')

# Build inverted index for fast lookup
word_to_verses = defaultdict(set)
for i, v in enumerate(verses):
    for w in v['text'].lower().replace(',','').replace('.','').replace(';','').replace(':','').split():
        if len(w) > 2:
            word_to_verses[w].add(i)

test_cases = [
    ('fer god so luvd the wurld', 'John 3:16'),
    ('the lord iz my sheperd i shal not wont', 'Psalms 23:1'),
    ('in the begining god created the hevens and the erth', 'Genesis 1:1'),
    ('blessed are the poor in spirrit for theres is the kingdom of heven', 'Matthew 5:3'),
    ('i can do all things threw crist who strenghthens me', 'Philippians 4:13'),
    ('for the wages of sin is deth', 'Romans 6:23'),
    ('trust in the lort with all thine hart', 'Proverbs 3:5'),
    ('the trooth shall make you free', 'John 8:32'),
]

def edit_dist(a, b):
    m, n = len(a), len(b)
    if abs(m-n) > 3: return 99
    dp = list(range(n+1))
    for i in range(1, m+1):
        prev, dp[0] = dp[0], i
        for j in range(1, n+1):
            temp = dp[j]
            dp[j] = min(dp[j]+1, dp[j-1]+1, prev+(0 if a[i-1]==b[j-1] else 1))
            prev = temp
    return dp[n]

print('\n=== Spelling Error Resilience Test ===\n')
for misspelled, expected in test_cases:
    query_words = [w for w in misspelled.lower().split() if len(w) > 2]
    
    # Get candidate verses (any word match or fuzzy match)
    candidates = set()
    for qw in query_words:
        if qw in word_to_verses:
            candidates.update(word_to_verses[qw])
        # Fuzzy: check words with edit distance <= 2
        for vw, idxs in word_to_verses.items():
            if abs(len(qw)-len(vw)) <= 2 and edit_dist(qw, vw) <= 2:
                candidates.update(idxs)
    
    # Score candidates
    scores = []
    for i in candidates:
        v = verses[i]
        verse_words = v['text'].lower().replace(',','').replace('.','').replace(';','').split()
        score = 0
        for qw in query_words:
            best_d = 99
            for vw in verse_words:
                d = edit_dist(qw, vw)
                best_d = min(best_d, d)
                if d == 0: break
            if best_d <= 2:
                score += (1.0 - best_d / max(len(qw), 1))
        scores.append((score, i))
    
    scores.sort(reverse=True)
    if not scores:
        print(f'Input: "{misspelled}" -> NO MATCHES')
        continue
    
    v = verses[scores[0][1]]
    ref = f"{v['book']} {v['chapter']}:{v['verse']}"
    hit = 'MATCH' if expected.split()[0] in ref else 'MISS'
    print(f'Input:    "{misspelled}"')
    print(f'Expected: {expected}')
    print(f'Got:      {ref} (score: {scores[0][0]:.2f}) {hit}')
    print(f'Text:     "{v["text"][:90]}..."')
    for rank, (sc, idx) in enumerate(scores[1:4], 2):
        vv = verses[idx]
        print(f'  [{rank}] {vv["book"]} {vv["chapter"]}:{vv["verse"]} (score: {sc:.2f})')
    print()
